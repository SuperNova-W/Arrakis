#!/usr/bin/env bash
set -euo pipefail

quarter=${1:?usage: download_nport_archive.sh <YYYYqN> <output-directory>}
output_dir=${2:?usage: download_nport_archive.sh <YYYYqN> <output-directory>}

if [[ ! "$quarter" =~ ^20[0-9]{2}q[1-4]$ ]]; then
    echo "invalid quarter '$quarter'; expected YYYYq1 through YYYYq4" >&2
    exit 2
fi
if [[ -z "${SEC_USER_AGENT:-}" || "$SEC_USER_AGENT" != *"@"* ]]; then
    echo "set SEC_USER_AGENT to an identifying product/version and contact email per SEC fair-access guidance" >&2
    exit 2
fi

command -v curl >/dev/null
command -v unzip >/dev/null

sha256_file() {
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    elif command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        echo "install shasum or sha256sum to record the SEC archive checksum" >&2
        return 1
    fi
}

mkdir -p "$output_dir"
archive="$output_dir/${quarter}_nport.zip"
partial="$archive.partial"
trap 'rm -f "$partial"' EXIT INT TERM

url="https://www.sec.gov/files/dera/data/form-n-port-data-sets/${quarter}_nport.zip"
curl --fail --location --show-error --retry 3 --retry-delay 2 \
    --user-agent "$SEC_USER_AGENT" --output "$partial" "$url"
unzip -tqq "$partial"
digest=$(sha256_file "$partial")

if [[ -e "$archive" ]]; then
    existing_digest=$(sha256_file "$archive")
    if [[ "$existing_digest" == "$digest" ]]; then
        printf '%s  %s\n' "$digest" "$(basename "$archive")" > "$archive.sha256"
        echo "identical SEC N-PORT archive already present: $archive"
        exit 0
    fi
    echo "refusing to replace different existing archive: $archive" >&2
    exit 1
fi

mv "$partial" "$archive"
trap - EXIT INT TERM
printf '%s  %s\n' "$digest" "$(basename "$archive")" > "$archive.sha256"
echo "downloaded and verified SEC N-PORT archive: $archive"
