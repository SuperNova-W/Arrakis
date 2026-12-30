#include "arrakis/straddle/model.hpp"

#include <boost/json.hpp>
#include <openssl/evp.h>
#include <xgboost/c_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <numbers>
#include <set>
#include <sstream>
#include <stdexcept>

namespace arrakis::straddle {
namespace {
namespace json = boost::json;
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    return {std::istreambuf_iterator<char>(in), {}};
}

std::string sha256(const std::string& data) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_Digest(data.data(), data.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1) throw std::runtime_error("sha256 failed");
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned int i = 0; i < size; ++i) {
        out += hex[digest[i] >> 4U];
        out += hex[digest[i] & 15U];
    }
    return out;
}

void check(int status, const char* what) {
    if (status != 0) throw std::runtime_error(std::string(what) + ": " + XGBGetLastError());
}

// Rises with x; the last matching point wins when points repeat, as in numpy.interp.
double interpolate(double x, const std::vector<double>& xs, const std::vector<double>& ys) {
    if (x < xs.front()) return ys.front();
    if (x >= xs.back()) return ys.back();
    const auto j = static_cast<std::size_t>(std::upper_bound(xs.begin(), xs.end(), x) - xs.begin()) - 1;
    if (xs[j] == x) return ys[j];
    return ys[j] + (ys[j + 1] - ys[j]) / (xs[j + 1] - xs[j]) * (x - xs[j]);
}

double normal_quantile(double p) {
    // Bisection on the normal distribution function: slow but exact enough and simple.
    double lo = -10.0, hi = 10.0;
    for (int i = 0; i < 80; ++i) {
        const double mid = (lo + hi) / 2.0;
        (0.5 * std::erfc(-mid / std::numbers::sqrt2) < p ? lo : hi) = mid;
    }
    return (lo + hi) / 2.0;
}
}  // namespace

double quantile_normal(double value, const std::vector<double>& quantiles, const std::vector<double>& references) {
    constexpr double threshold = 1e-7;
    double p = 0.0;
    if (value - threshold < quantiles.front()) {
        p = 0.0;
    } else if (value + threshold > quantiles.back()) {
        p = 1.0;
    } else {
        std::vector<double> xs(quantiles.rbegin(), quantiles.rend());
        std::vector<double> ys(references.rbegin(), references.rend());
        for (auto& x : xs) x = -x;
        for (auto& y : ys) y = -y;
        p = 0.5 * (interpolate(value, quantiles, references) - interpolate(-value, xs, ys));
    }
    const double edge = 5.199337582290661;  // normal quantile of 1 - 1e-7, scikit-learn's clip
    if (p <= 0.0) return -edge;
    if (p >= 1.0) return edge;
    return std::clamp(normal_quantile(p), -edge, edge);
}

struct Model::Impl {
    BoosterHandle booster = nullptr;
    std::vector<std::string> first, second;
    std::vector<double> medians, references;
    std::vector<std::vector<double>> quantiles, biases;
    std::vector<std::vector<std::vector<double>>> weights;  // neural net: layer, output, input
    std::vector<std::vector<double>> support;               // SVM: support vectors, already scaled
    std::vector<double> dual;
    double gamma = 0.0, offset = 0.0;
    ~Impl() {
        if (booster != nullptr) XGBoosterFree(booster);
    }
};

Model::Model(const std::filesystem::path& directory) : impl_(std::make_unique<Impl>()) {
    const auto spec = json::parse(read_file(directory / "stage2.json")).as_object();
    const std::string stage1 = read_file(directory / "stage1.json");
    if (sha256(stage1) != json::value_to<std::string>(spec.at("stage1_sha256"))) throw std::runtime_error("stage1.json does not match stage2.json");
    id_ = json::value_to<std::string>(spec.at("model_id"));
    auto& m = *impl_;
    m.first = json::value_to<std::vector<std::string>>(spec.at("stage1_features"));
    m.second = json::value_to<std::vector<std::string>>(spec.at("stage2_features"));
    m.medians = json::value_to<std::vector<double>>(spec.at("medians"));
    m.references = json::value_to<std::vector<double>>(spec.at("references"));
    m.quantiles = json::value_to<std::vector<std::vector<double>>>(spec.at("quantiles"));
    const auto n = m.second.size();
    bool ok = n > 0 && m.medians.size() == n && m.quantiles.size() == n && m.references.size() > 1;
    for (const auto& q : m.quantiles) ok = ok && q.size() == m.references.size();
    const auto* kind = spec.if_contains("stage2_kind");
    if (kind != nullptr && json::value_to<std::string>(*kind) == "svm_rbf") {
        m.support = json::value_to<std::vector<std::vector<double>>>(spec.at("support_vectors"));
        m.dual = json::value_to<std::vector<double>>(spec.at("dual_coefficients"));
        m.gamma = spec.at("gamma").to_number<double>();
        // The SVM predicts a typical outcome; the correction moves it to the average, which big winners pull up.
        m.offset = spec.at("intercept").to_number<double>() + spec.at("level_correction").to_number<double>();
        ok = ok && !m.support.empty() && m.support.size() == m.dual.size() && m.gamma > 0 && std::isfinite(m.offset) &&
             std::all_of(m.support.begin(), m.support.end(), [&](const auto& row) { return row.size() == n; });
    } else if (kind == nullptr || json::value_to<std::string>(*kind) == "neural_net") {
        m.weights = json::value_to<std::vector<std::vector<std::vector<double>>>>(spec.at("weights"));
        m.biases = json::value_to<std::vector<std::vector<double>>>(spec.at("biases"));
        ok = ok && !m.weights.empty() && m.weights.size() == m.biases.size();
        std::size_t width = n;
        for (std::size_t l = 0; ok && l < m.weights.size(); ++l) {
            ok = m.weights[l].size() == m.biases[l].size() &&
                 std::all_of(m.weights[l].begin(), m.weights[l].end(), [&](const auto& row) { return row.size() == width; });
            width = m.weights[l].size();
        }
        ok = ok && width == 1;
    } else {
        throw std::runtime_error("stage2.json has an unknown stage2_kind");
    }
    if (!ok) throw std::runtime_error("stage2.json has inconsistent sizes");
    check(XGBoosterCreate(nullptr, 0, &m.booster), "create booster");
    check(XGBoosterLoadModelFromBuffer(m.booster, stage1.data(), stage1.size()), "load stage 1");
    bst_ulong features = 0;
    check(XGBoosterGetNumFeature(m.booster, &features), "stage 1 features");
    if (features != m.first.size()) throw std::runtime_error("stage 1 expects a different number of inputs");
}

Model::~Model() = default;

Model::Output Model::predict(const Inputs& inputs) const {
    const auto& m = *impl_;
    const auto get = [&](const std::string& name) {
        const auto it = inputs.find(name);
        if (it == inputs.end()) throw std::invalid_argument("missing input " + name);
        return std::isfinite(it->second) ? it->second : kNan;
    };
    std::vector<float> row;
    for (const auto& name : m.first) row.push_back(static_cast<float>(get(name)));
    DMatrixHandle raw = nullptr;
    check(XGDMatrixCreateFromMat(row.data(), 1, static_cast<bst_ulong>(row.size()), std::numeric_limits<float>::quiet_NaN(), &raw), "stage 1 input");
    const std::unique_ptr<void, int (*)(DMatrixHandle)> matrix(raw, &XGDMatrixFree);
    const bst_ulong* shape = nullptr;
    bst_ulong dims = 0;
    const float* prediction = nullptr;
    check(XGBoosterPredictFromDMatrix(m.booster, raw, R"({"type":0,"training":false,"iteration_begin":0,"iteration_end":0,"strict_shape":true})",
                                      &shape, &dims, &prediction), "stage 1 predict");
    Output out;
    out.relative_move = static_cast<double>(prediction[0]);
    const double move = out.relative_move * get("rv63");
    std::vector<double> x;
    for (std::size_t i = 0; i < m.second.size(); ++i) {
        const auto& name = m.second[i];
        double v = name == "pm" ? move : name == "pm_im" ? move / get("iml") : get(name);
        if (!std::isfinite(v)) v = m.medians[i];
        x.push_back(quantile_normal(v, m.quantiles[i], m.references));
    }
    if (!m.support.empty()) {
        out.predicted_ratio = m.offset;
        for (std::size_t v = 0; v < m.support.size(); ++v) {
            double distance = 0.0;
            for (std::size_t i = 0; i < x.size(); ++i) distance += (x[i] - m.support[v][i]) * (x[i] - m.support[v][i]);
            out.predicted_ratio += m.dual[v] * std::exp(-m.gamma * distance);
        }
        return out;
    }
    for (std::size_t l = 0; l < m.weights.size(); ++l) {
        std::vector<double> next(m.biases[l]);
        for (std::size_t j = 0; j < next.size(); ++j) {
            for (std::size_t i = 0; i < x.size(); ++i) next[j] += m.weights[l][j][i] * x[i];
            if (l + 1 < m.weights.size()) next[j] = std::max(0.0, next[j]);
        }
        x = std::move(next);
    }
    out.predicted_ratio = x.front();
    return out;
}

std::vector<std::string> Model::required_inputs() const {
    std::set<std::string> names(impl_->first.begin(), impl_->first.end());
    names.insert(impl_->second.begin(), impl_->second.end());
    names.erase("pm");  // both come from stage 1
    names.erase("pm_im");
    names.insert({"rv63", "iml"});
    return {names.begin(), names.end()};
}

std::vector<InputRow> read_inputs(const std::filesystem::path& csv, const std::vector<std::string>& required) {
    std::ifstream in(csv);
    if (!in) throw std::runtime_error("cannot open " + csv.string());
    const auto fields = [](const std::string& line) {
        std::vector<std::string> out;
        std::stringstream s(line);
        for (std::string f; std::getline(s, f, ',');) out.push_back(f);
        if (!line.empty() && line.back() == ',') out.emplace_back();
        return out;
    };
    std::string line;
    std::getline(in, line);
    const auto header = fields(line);
    const std::vector<std::string> lead{"symbol", "report_date", "as_of", "entry_date", "exit_date", "expiry"};
    if (header.size() <= lead.size() || !std::equal(lead.begin(), lead.end(), header.begin())) throw std::runtime_error("unexpected header in " + csv.string());
    for (const auto& name : required)
        if (std::find(header.begin(), header.end(), name) == header.end()) throw std::runtime_error("missing input " + name + " in " + csv.string());
    std::vector<InputRow> out;
    while (std::getline(in, line)) {
        const auto r = fields(line);
        if (r.size() != header.size()) throw std::runtime_error("wrong field count in " + csv.string());
        InputRow row;
        row.forecast = {r[0], r[1], r[2], r[3], r[4], r[5], 0.0, ""};
        for (std::size_t i = lead.size(); i < r.size(); ++i) {
            std::size_t used = 0;
            const double v = r[i].empty() ? kNan : std::stod(r[i], &used);
            if (used != r[i].size()) throw std::runtime_error("bad number in " + header[i]);
            row.inputs.emplace(header[i], v);
        }
        out.push_back(std::move(row));
    }
    return out;
}

}  // namespace arrakis::straddle
