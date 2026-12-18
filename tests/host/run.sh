#!/usr/bin/env bash
# 主机侧回归测试（无需交叉工具链、无需真机）
set -euo pipefail

cd "$(dirname "$0")"
ROOT=../..

CC="${CC:-gcc}"
CFLAGS="-std=gnu11 -Wall -Wextra"

echo "=== [1/7] 日志模块回归 ==="
"$CC" $CFLAGS -DLOG_ENABLE=1 -Ishim -I"$ROOT/app/core" \
    log_test.c "$ROOT/app/core/log.c" \
    -o log_test
./log_test

echo
echo "=== [2/7] Modbus 协议回归 ==="
"$CC" $CFLAGS -Ishim \
    -I"$ROOT/components/protocol" \
    -I"$ROOT/components/crc16" \
    modbus_test.c stubs.c \
    "$ROOT/components/protocol/modbus_slave.c" \
    "$ROOT/components/crc16/crc16.c" \
    -o modbus_test
./modbus_test

echo
echo "=== [3/7] 加热状态机回归（含关机失效用例） ==="
"$CC" $CFLAGS \
    -I"$ROOT/app/service" \
    -I"$ROOT/components/pid" \
    heat_control_test.c \
    "$ROOT/app/service/heat_control.c" \
    "$ROOT/components/pid/pid.c" \
    -lm -o heat_control_test
./heat_control_test

echo
echo "=== [4/7] NTC 驱动回归 ==="
"$CC" $CFLAGS -Ishim -I"$ROOT/bsp" \
    ntc_test.c "$ROOT/bsp/bsp_ntc.c" -o ntc_test
./ntc_test

echo
echo "=== [5/7] AT 解析回归 ==="
"$CC" $CFLAGS -I"$ROOT/components/protocol" \
    at_parser_test.c "$ROOT/components/protocol/at_parser.c" -o at_parser_test
./at_parser_test

echo
echo "=== [6/7] 字节环回归 ==="
"$CC" $CFLAGS -I"$ROOT/components/ringbuf" \
    byte_ring_test.c "$ROOT/components/ringbuf/byte_ring.c" \
    -o byte_ring_test
./byte_ring_test

echo
echo "=== [7/7] BT401 成帧器回归 ==="
"$CC" $CFLAGS -Ishim -I"$ROOT/components/protocol" -I"$ROOT/components/crc16" \
    bt401_framer_test.c stubs.c \
    "$ROOT/components/protocol/bt401_framer.c" \
    "$ROOT/components/crc16/crc16.c" \
    -o bt401_framer_test
./bt401_framer_test

echo
echo "=== 全部主机测试通过 ==="
