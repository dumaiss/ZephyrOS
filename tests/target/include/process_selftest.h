/* KonaOS process/EXE acceptance constants (test only).
 *
 * Shared by tests/target/process/ (target) and the tests/subsys/ fixture
 * generators, which parse this header so the two cannot drift.  Not part of the native ABI.
 */

#ifndef KONAOS_TARGET_PROCESS_SELFTEST_H
#define KONAOS_TARGET_PROCESS_SELFTEST_H

/* exetest program exit status: pass = PASS | bank, fail = FAIL | code.
 * A bank in the low byte proves which application bank executed the
 * same ROMFS payload. */
#define KOS_PCST_EXETEST_PASS 0xA500u
#define KOS_PCST_EXETEST_FAIL 0x0100u

/* exetest internal check codes (low byte of a failing status). */
#define KOS_PCST_ZT_FAIL_BSS     0x01u
#define KOS_PCST_ZT_FAIL_IMAGE   0x02u
#define KOS_PCST_ZT_FAIL_STACK   0x03u
#define KOS_PCST_ZT_FAIL_GETINFO 0x04u
#define KOS_PCST_ZT_FAIL_WRITE   0x05u

/* Native loader-outcome program status. */
#define KOS_PCST_EXE2_PASS 0xB500u
#define KOS_PCST_EXE2_FAIL 0x0200u

/* Program check codes (low byte of a failing status). */
#define KOS_PCST_Z2_FAIL_BSS     0x01u /* BSS not zeroed                  */
#define KOS_PCST_Z2_FAIL_MARK    0x02u /* bank was cleared                */
#define KOS_PCST_Z2_FAIL_IMAGE   0x03u /* image bytes wrong               */
#define KOS_PCST_Z2_FAIL_SEGINFO 0x04u /* SYS_SEG_INFO wrong/not refused  */
#define KOS_PCST_Z2_FAIL_SEGDATA 0x05u /* segment payload wrong           */
#define KOS_PCST_Z2_FAIL_SEGBSS  0x06u /* segment BSS not zeroed          */
#define KOS_PCST_Z2_FAIL_FREE    0x07u /* SYS_XMEM_FREE accepted a segment*/
#define KOS_PCST_Z2_FAIL_WRITE   0x08u /* segment write-back failed       */
#define KOS_PCST_Z2_FAIL_GETINFO 0x09u /* GETINFO failed                  */

/* The pattern the kernel test writes into the child's bank outside its
 * image, BSS and stack.  The loader must leave it alone (4.8). */
#define KOS_PCST_EXE2_MARK_ADDR 0xD000u
#define KOS_PCST_EXE2_MARK_0 0x5Au
#define KOS_PCST_EXE2_MARK_1 0x69u
#define KOS_PCST_EXE2_MARK_2 0xA5u
#define KOS_PCST_EXE2_MARK_3 0xC3u

/* Segment fixture pins: the sizes and patterns
 * tests/subsys/gen_exe2_segments.py writes and the programs expect.  The
 * native tests also check the packed containers against these sizes. */
#define KOS_PCST_SEG_IMAGE  1024u
#define KOS_PCST_SEG_BSS    64u
#define KOS_PCST_SEG_MUL    7u
#define KOS_PCST_SEG_ADD    0x13u
#define KOS_PCST_BIG1_IMAGE 32760u
#define KOS_PCST_BIG1_BSS   8u
#define KOS_PCST_BIG1_MUL   11u
#define KOS_PCST_BIG1_ADD   0x29u
#define KOS_PCST_BIG2_IMAGE 32760u
#define KOS_PCST_BIG2_BSS   8u
#define KOS_PCST_BIG2_MUL   13u
#define KOS_PCST_BIG2_ADD   0x5Bu

#endif /* KONAOS_TARGET_PROCESS_SELFTEST_H */
