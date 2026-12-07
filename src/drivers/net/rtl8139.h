#ifndef RTL8139_H
#define RTL8139_H

#include <stdint.h>
#include <stdbool.h>

bool rtl8139_init(void);
bool rtl8139_send(const void *data, uint32_t len);
struct isr_frame;
void rtl8139_irq(struct isr_frame *frame);
const uint8_t *rtl8139_mac(void);
bool rtl8139_ready(void);
uint8_t rtl8139_irq_line(void);
uint32_t rtl8139_rx_count(void);
uint32_t rtl8139_tx_count(void);
void rtl8139_poll(void);

#endif
