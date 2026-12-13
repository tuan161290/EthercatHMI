/* SOEM commands of the E907's "ehmi" endpoint (ehmi_soem.c). */
#pragma once

/** printf to the UART console and the RPMsg endpoint (ehmi_e907.c). */
void ehmi_out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

void ehmi_soem_info(void);
void ehmi_soem_scan(void);  /* ecx_init + ecx_config_init, the slave list */
void ehmi_soem_brd(void);   /* one broadcast read: frame back or not, working counter */
void ehmi_soem_close(void);
