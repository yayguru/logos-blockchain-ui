#!/usr/bin/env bash
# Runs C++-built LEZ transfers through the real LEZ v0.4.1 state machine
# (lee::V03State::transition_from_public_transaction, via tools/w8vec in a local
# logos-execution-zone checkout). Local only: nothing is sent anywhere.
#   W8VEC=/workspace/lgxwin/lezsrc/v0.4.1/target/debug/w8vec tests/leztransfer_mock.sh
set -u
cd "$(dirname "$0")/.."
W8VEC=${W8VEC:-/workspace/lgxwin/lezsrc/v0.4.1/target/debug/w8vec}
ZONE=52a0e23142834d7fd34215a14622015982d3c0b2e5c0252a74addf9bb6671bcb
g++ -std=c++17 -O1 -I src tests/leztransfer_mock.cpp src/LezTransfer.cpp src/LezKeys.cpp -o /tmp/leztransfer_mock || exit 1
pass=0; fail=0
run() { # name expect nonce amount recipient balance key rbal
  local out wire key res
  out=$(/tmp/leztransfer_mock "$3" "$4" "$5") || { echo "FAIL $1 (build)"; fail=$((fail+1)); return; }
  wire=$(sed -n 's/^wire=//p' <<<"$out")
  key=$7; [ "$key" = cur ] && key=$(sed -n 's/^current_key=//p' <<<"$out")
  res=$("$W8VEC" verify "$wire" "$ZONE" "$6" "$key" "$8")
  if grep -q "^RESULT=$2" <<<"$res"; then echo "PASS $1 -> $(grep '^RESULT' <<<"$res") $(grep -E '^(sender|recipient)_balance' <<<"$res" | tr '\n' ' ')"; pass=$((pass+1));
  else echo "FAIL $1: $res"; fail=$((fail+1)); fi
}
R=2222222222222222222222222222222222222222222222222222222222222222
PK=8ca5e88efbcd3a65f175a58ea99d5ac84dce30286b373e6008e0fb3f442dcb85
run "nonce 0, recipient exists"              OK  0 1000 $R 5000000 initial 7
run "nonce 3, recipient exists (derived key)" OK  3 1000 $R 5000000 cur 7
run "never-used recipient + initial key"     OK  0 1000 key:$PK 5000000 initial absent
run "never-used recipient, no key"           ERR 0 1000 $R 5000000 initial absent
run "more than the balance"                  ERR 0 6000000 $R 5000000 initial 7
run "chain holds another key (nonce 3)"      ERR 3 1000 $R 5000000 00$(printf 'ab%.0s' {1..32}) 7
echo; echo "$pass passed, $fail failed"; [ $fail -eq 0 ]
