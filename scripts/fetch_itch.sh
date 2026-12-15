#!/usr/bin/env bash
# Downloads Nasdaq's public TotalView-ITCH 5.0 sample day (no account needed)
# and verifies it. ~4.7 GB.
set -euo pipefail
DATE=${DATE:-01302019}
SHA256_01302019=8c97b5b13bc451c012c2466fb7e258da134dab29aa47b67fe7b0088c78e870be
DIR=${DATA_DIR:-data}
FILE="$DIR/$DATE.NASDAQ_ITCH50.gz"
URL="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/$DATE.NASDAQ_ITCH50.gz"
mkdir -p "$DIR"
for i in 1 2 3 4 5; do
  curl -sS --fail -C - -o "$FILE" "$URL" && break
  echo "download interrupted, resuming (attempt $i)" >&2
  sleep 5
done
if [ "$DATE" = 01302019 ]; then
  echo "$SHA256_01302019  $FILE" | sha256sum -c -
else
  gzip -t "$FILE" && echo "$FILE: gzip OK (no pinned hash for $DATE)"
fi
