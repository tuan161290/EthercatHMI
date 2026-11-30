/*
 * The rotary app's PLC (LS XBM-DN32S) as remote IO: its inputs, its outputs and the Modbus
 * addresses they travel in (docs/ROTARY_CYCLE_IO.md). The sequence (seq.c) runs on this board.
 *
 * The PLC program (user, 2026-11-28) only copies:
 *   MOV P000 D000   inputs P0000..P000F  -> D0000, read here with FC03 (holding register 0)
 *   MOV M000 P002   coils M0000..M000F   -> outputs P0020..P002F; written here with FC05
 *   MOV P002 D002   outputs P0020..P002F -> D0002, read back here (RIO_R_OUT_ECHO)
 * with the XG5000 Modbus server's "Word write area" at D0000 and "Bit write area" at M0000
 * (Kconfig ROTARY_PLC_READ_ADDR, ROTARY_PLC_COIL_ADDR).
 */

#pragma once

/* ---- PLC -> board: read block at CONFIG_ROTARY_PLC_READ_ADDR ---- */
#define RIO_R_INPUTS      0  /*!< Input word: bit n = PLC input n (P0000..P000F) */
#define RIO_R_HEARTBEAT   1  /*!< Optional: incremented by the PLC every 100 ms. Used once it is seen to change */
#define RIO_R_OUT_ECHO    2  /*!< The output word as the PLC drives it */
#define RIO_R_COUNT       3

/* Input bits (PLC input n), the machine's IO list (user, 2026-11-30). There is no Stop or Reset
 * button: Stop and Reset are on the HMI's Main page. */
#define RIO_IN_ESTOP_OK   (1u << 0)  /*!< P0000 EMG. Assumed NC: 1 = released, so a broken wire reads as E-stop */
#define RIO_IN_START1     (1u << 1)  /*!< P0001 Start button 1, NO */
#define RIO_IN_START2     (1u << 2)  /*!< P0002 Start button 2, NO */

/* ---- Board -> PLC ----
 * The output word goes out as 16 single coils (field.c, plc_coils()). The optional register block
 * at CONFIG_ROTARY_PLC_WRITE_ADDR (CONFIG_ROTARY_PLC_WRITE_COUNT words, 0 = none) carries the
 * same word plus a heartbeat and the result, for a PLC that wants them (a watchdog, say). */
#define RIO_W_OUTPUTS     0  /*!< Output word: bit n = PLC output n (coil n) */
#define RIO_W_HEARTBEAT   1  /*!< Incremented by the board every exchange: the PLC's watchdog */
#define RIO_W_RESULT      2  /*!< rio_result_t of the last cycle */
#define RIO_W_MAXDIFF_UM  3  /*!< Largest height difference of the last cycle, um (int16, saturated) */
#define RIO_W_CYCLES      4  /*!< Cycle counter, low 16 bits */
#define RIO_W_COUNT       5

/* Output bits (PLC output n = coil n), the machine's IO list (user, 2026-11-30). */
#define RIO_OUT_OK_LAMP   (1u << 0)  /*!< P0020 LED OK: last cycle OK, until the next start */
#define RIO_OUT_NG_LAMP   (1u << 1)  /*!< P0021 LED NG: last cycle NG, until the next start */
#define RIO_OUT_BUSY      (1u << 2)  /*!< P0022 LED BUSY: steady while a cycle runs, blinking on an alarm */
#define RIO_OUT_START_LED (1u << 8)  /*!< P0028 LED of the start buttons: lit while a cycle (or ORG) runs */
#define RIO_OUT_BUZZER    (1u << 9)  /*!< P0029 Buzzer: NG (T04), alarm (beeping, T05) */

typedef enum {
    RIO_RESULT_NONE = 0,
    RIO_RESULT_OK = 1,
    RIO_RESULT_NG = 2,
    RIO_RESULT_ERROR = 3,   /*!< No result: measurement or machine error */
    RIO_RESULT_ABORTED = 4, /*!< Stopped by the operator */
    RIO_RESULT_MASTER = 5,  /*!< A master cycle stored the master heights (no OK/NG, not counted) */
    RIO_RESULT_RUNNING = 10,
} rio_result_t;
