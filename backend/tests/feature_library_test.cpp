#include "arrakis/model/feature_library.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace {
using arrakis::model::features::Bar;
using arrakis::model::features::calculate;
std::vector<Bar> bars(){std::vector<Bar> x;for(int i=0;i<300;++i){double c=100.0+static_cast<double>(i);x.push_back({"2020-01-01",c-0.2,c+1.0,c-1.0,c,1000.0+static_cast<double>(i)});}return x;}
double value(const std::vector<arrakis::model::features::NamedValue>& x,const std::string& n){for(const auto& v:x)if(v.name==n)return v.value;return NAN;}
}
TEST(FeatureLibraryV3, SchemaNamesAndValuesStayAligned){auto b=bars();auto v=calculate(b,299);EXPECT_EQ(v.size(),arrakis::model::features::schema().size());EXPECT_FALSE(arrakis::model::features::schema_hash().empty());for(std::size_t i=0;i<v.size();++i)EXPECT_EQ(v[i].name,arrakis::model::features::schema()[i].first);}
TEST(FeatureLibraryV3, GoldenReturnAndGap){auto b=bars();auto v=calculate(b,299);EXPECT_NEAR(value(v,"return_1"),1.0/398.0,1e-12);EXPECT_NEAR(value(v,"gap_open_prev_close"),0.8/398.0,1e-12);EXPECT_NEAR(value(v,"drawdown_252"),0.0,1e-12);}
TEST(FeatureLibraryV3, AppendingFutureBarsCannotChangeFeatures) {
    const auto history = bars();
    for (const std::size_t index : {0, 20, 21, 200, 251, 252, 299}) {
        SCOPED_TRACE(index);
        const std::vector<Bar> prefix(history.begin(), history.begin() + index + 1);
        const auto observed = calculate(prefix, index);
        const auto complete = calculate(history, index);
        ASSERT_EQ(observed.size(), complete.size());
        for (std::size_t column = 0; column < observed.size(); ++column) {
            SCOPED_TRACE(observed[column].name);
            if (std::isnan(observed[column].value)) {
                EXPECT_TRUE(std::isnan(complete[column].value));
            } else {
                EXPECT_DOUBLE_EQ(observed[column].value, complete[column].value);
            }
        }
    }
}

TEST(FeatureLibraryV3, LongRangeAndObvAreMissingDuringWarmup) {
    const auto history = bars();
    const auto long_range_warmup = calculate(history, 251);
    for (const auto* name : {"dist_52w_high", "dist_52w_low", "drawdown_252"}) {
        EXPECT_TRUE(std::isnan(value(long_range_warmup, name)));
        EXPECT_TRUE(std::isfinite(value(calculate(history, 252), name)));
    }
    EXPECT_TRUE(std::isnan(value(calculate(history, 20), "obv_slope_21")));
    EXPECT_TRUE(std::isfinite(value(calculate(history, 21), "obv_slope_21")));
}
TEST(FeatureLibraryV3, NewsUsesSuppliedPointInTimeValues){auto b=bars();arrakis::model::features::News n;n.available=true;n.sentiment=0.25;n.article_count=3;n.embedding[2]=0.75;auto v=calculate(b,299,n);EXPECT_DOUBLE_EQ(value(v,"sentiment_momentum_5"),0.25);EXPECT_DOUBLE_EQ(value(v,"news_volume_shock_21"),3);EXPECT_DOUBLE_EQ(value(v,"embedding_2"),0.75);EXPECT_DOUBLE_EQ(value(v,"has_news"),1.0);}
TEST(FeatureLibraryV32, MissingNewsIsExplicitAndFlagged){auto b=bars();auto v=calculate(b,299);EXPECT_TRUE(std::isnan(value(v,"sentiment_momentum_5")));EXPECT_TRUE(std::isnan(value(v,"embedding_0")));EXPECT_DOUBLE_EQ(value(v,"has_news"),0.0);}
TEST(FeatureLibraryV32, WeeklyReleaseLagDoesNotExposeRecentObservation){const std::map<std::string,double> x{{"2024-01-05",2.0},{"2024-01-12",3.0},{"2024-01-19",99.0}};EXPECT_DOUBLE_EQ(arrakis::model::features::release_lagged_value(x,"2024-01-17",7),2.0);}
TEST(FeatureLibraryV32, MonthlyReleaseLagDoesNotExposeRecentObservation){const std::map<std::string,double> x{{"2024-01-01",10.0},{"2024-02-01",20.0},{"2024-03-01",99.0}};EXPECT_DOUBLE_EQ(arrakis::model::features::release_lagged_value(x,"2024-03-15",45),10.0);}
TEST(FeatureLibraryV32, ReleaseLaggedPastValueIgnoresFuturePerturbation){std::map<std::string,double> a{{"2024-01-01",1.0},{"2024-01-10",2.0}},b=a;b["2024-01-10"]=200.0;EXPECT_DOUBLE_EQ(arrakis::model::features::release_lagged_value(a,"2024-01-08",0),arrakis::model::features::release_lagged_value(b,"2024-01-08",0));}
