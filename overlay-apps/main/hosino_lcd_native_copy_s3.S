// SPDX-License-Identifier: Apache-2.0
// ESP32-S3 windowed ABI: a2 src, a3 dst, a4 src stride in bytes,
// a5 negative destination stride in bytes, a6 nonzero to byte-swap.
// QR0..7 hold transient data, as in ESP-DSP's aes3 leaf kernels.
    .macro transpose_q_rows
    ee.vzip.16 q0, q4
    ee.vzip.16 q1, q5
    ee.vzip.16 q2, q6
    ee.vzip.16 q3, q7
    ee.vzip.16 q0, q2
    ee.vzip.16 q1, q3
    ee.vzip.16 q4, q6
    ee.vzip.16 q5, q7
    ee.vzip.16 q0, q1
    ee.vzip.16 q2, q3
    ee.vzip.16 q4, q5
    ee.vzip.16 q6, q7
    .endm
    .section .text.hosino_lcd_s3_transpose8,"ax",@progbits
    .align  4
    .global hosino_lcd_s3_transpose8
    .type   hosino_lcd_s3_transpose8,@function
hosino_lcd_s3_transpose8:
    entry   a1, 32
    .macro read_row reg
    ee.vld.128.ip \reg, a2, 0
    add a2, a2, a4
    .endm
    .macro write_column reg
    ee.vst.128.ip \reg, a3, 0
    add a3, a3, a5
    .endm

    read_row q0
    read_row q1
    read_row q2
    read_row q3
    read_row q4
    read_row q5
    read_row q6
    read_row q7

    // Interleave row pairs then quartets. The final vectors are columns.
    transpose_q_rows

    beqz a6, .Lhost_order
    // Unzip even/odd bytes and interleave in the opposite order. The two
    // byte-swapped columns land in opposite registers.
    .macro swap_write first, second
    ee.vunzip.8 \first, \second
    ee.vzip.8 \second, \first
    write_column \second
    write_column \first
    .endm
    swap_write q0, q1
    swap_write q2, q3
    swap_write q4, q5
    swap_write q6, q7
    retw.n

.Lhost_order:
    write_column q0
    write_column q1
    write_column q2
    write_column q3
    write_column q4
    write_column q5
    write_column q6
    write_column q7
    retw.n
    .size hosino_lcd_s3_transpose8, . - hosino_lcd_s3_transpose8

// Rotate a horizontal run of adjacent 8x8 tiles. Four tiles consume a
// complete 64-byte source cache line on each of the eight input rows.
// a7 is a strictly positive tile count. XP advances the address after
// each access by the signed stride register.
    .section .text.hosino_lcd_s3_transpose_run,"ax",@progbits
    .align 4
    .global hosino_lcd_s3_transpose_run
    .type hosino_lcd_s3_transpose_run,@function
hosino_lcd_s3_transpose_run:
    entry a1, 32
.Lrun_tile:
    addi a8, a2, 16
    ee.vld.128.xp q0, a2, a4
    ee.vld.128.xp q1, a2, a4
    ee.vld.128.xp q2, a2, a4
    ee.vld.128.xp q3, a2, a4
    ee.vld.128.xp q4, a2, a4
    ee.vld.128.xp q5, a2, a4
    ee.vld.128.xp q6, a2, a4
    ee.vld.128.ip q7, a2, 0
    transpose_q_rows
    beqz a6, .Lrun_host
    .macro swap_store_xp first, second
    ee.vunzip.8 \first, \second
    ee.vzip.8 \second, \first
    ee.vst.128.xp \second, a3, a5
    ee.vst.128.xp \first, a3, a5
    .endm
    swap_store_xp q0, q1
    swap_store_xp q2, q3
    swap_store_xp q4, q5
    swap_store_xp q6, q7
    j .Lrun_next
.Lrun_host:
    ee.vst.128.xp q0, a3, a5
    ee.vst.128.xp q1, a3, a5
    ee.vst.128.xp q2, a3, a5
    ee.vst.128.xp q3, a3, a5
    ee.vst.128.xp q4, a3, a5
    ee.vst.128.xp q5, a3, a5
    ee.vst.128.xp q6, a3, a5
    ee.vst.128.xp q7, a3, a5
.Lrun_next:
    mov.n a2, a8
    addi.n a7, a7, -1
    bnez a7, .Lrun_tile
    retw.n
    .size hosino_lcd_s3_transpose_run, . - hosino_lcd_s3_transpose_run

    .section .text.hosino_lcd_s3_transpose_vertical,"ax",@progbits
    .align 4
    .global hosino_lcd_s3_transpose_vertical
    .type hosino_lcd_s3_transpose_vertical,@function
hosino_lcd_s3_transpose_vertical:
    entry a1, 32
.Lqav_tile:
    addi a8, a3, 16
    ee.vld.128.xp q0, a2, a4
    ee.vld.128.xp q1, a2, a4
    ee.vld.128.xp q2, a2, a4
    ee.vld.128.xp q3, a2, a4
    ee.vld.128.xp q4, a2, a4
    ee.vld.128.xp q5, a2, a4
    ee.vld.128.xp q6, a2, a4
    ee.vld.128.xp q7, a2, a4
    transpose_q_rows
    beqz a6, .Lqav_host

    swap_store_xp q0, q1
    swap_store_xp q2, q3
    swap_store_xp q4, q5
    swap_store_xp q6, q7
    j .Lqav_next
.Lqav_host:
    ee.vst.128.xp q0, a3, a5
    ee.vst.128.xp q1, a3, a5
    ee.vst.128.xp q2, a3, a5
    ee.vst.128.xp q3, a3, a5
    ee.vst.128.xp q4, a3, a5
    ee.vst.128.xp q5, a3, a5
    ee.vst.128.xp q6, a3, a5
    ee.vst.128.xp q7, a3, a5
.Lqav_next:
    mov.n a3, a8
    addi.n a7, a7, -1
    bnez a7, .Lqav_tile
    retw.n
    .size hosino_lcd_s3_transpose_vertical, . - hosino_lcd_s3_transpose_vertical
