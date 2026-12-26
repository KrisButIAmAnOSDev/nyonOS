#ifndef SERIAL_H
#define SERIAL_H
#include <stdint.h>
void serial_init(void);
void serial_putchar(char c);
void serial_flush(void);
void serial_rx_poll(void);
#endif
