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

/* Input bits (PLC input n). NC contacts read 1 when healthy, so a broken wire reads as "stop". */
#define RIO_IN_START1     (1u << 0)  /*!< Start button 1 (left), NO */
#define RIO_IN_START2     (1u << 1)  /*!< Start button 2 (right), NO */
#define RIO_IN_STOP_OK    (1u << 2)  /*!< Stop button, NC: 1 = not pressed */
#define RIO_IN_RESET      (1u << 3)  /*!< Reset button, NO */
#define RIO_IN_ESTOP_OK   (1u << 4)  /*!< E-stop safety relay feedback, NC: 1 = E-stop released */
#define RIO_IN_PART       (1u << 5)  /*!< Part present sensor: 1 = part on the fixture (option) */
#define RIO_IN_DOOR_OK    (1u << 6)  /*!< Guard / light curtain, NC: 1 = closed (option) */
#define RIO_IN_PROBE_UP   (1u << 7)  /*!< Probe cylinder up sensor (option) */
#define RIO_IN_PROBE_DOWN (1u << 8)  /*!< Probe cylinder down sensor (option) */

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

/* Output bits (PLC output n). */
#define RIO_OUT_GREEN     (1u << 0)  /*!< Tower lamp green: cycle running */
#define RIO_OUT_YELLOW    (1u << 1)  /*!< Tower lamp yellow: ready (steady) / not ready (blinking) */
#define RIO_OUT_RED       (1u << 2)  /*!< Tower lamp red: alarm */
#define RIO_OUT_BUZZER    (1u << 3)  /*!< NG and alarms */
#define RIO_OUT_OK_LAMP   (1u << 4)  /*!< Result lamp OK */
#define RIO_OUT_NG_LAMP   (1u << 5)  /*!< Result lamp NG */
#define RIO_OUT_START_LED (1u << 6)  /*!< Lamps of the two start buttons: start allowed */
#define RIO_OUT_PROBE_DN  (1u << 7)  /*!< Probe cylinder valve: 1 = down (option) */
#define RIO_OUT_RES_OK    (1u << 8)  /*!< Result OK to the next machine / operator (held until next start) */
#define RIO_OUT_RES_NG    (1u << 9)  /*!< Result NG */

typedef enum {
    RIO_RESULT_NONE = 0,
    RIO_RESULT_OK = 1,
    RIO_RESULT_NG = 2,
    RIO_RESULT_ERROR = 3,   /*!< No result: measurement or machine error */
    RIO_RESULT_ABORTED = 4, /*!< Stopped by the operator */
    RIO_RESULT_RUNNING = 10,
} rio_result_t;
