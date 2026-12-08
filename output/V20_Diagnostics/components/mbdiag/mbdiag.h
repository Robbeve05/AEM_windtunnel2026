#pragma once
#include "mbdiag_core.h"
void mbdiag_init(void);
void mbdiag_begin(uint32_t id,const char *op,uint8_t slave,uint8_t function,uint16_t reg,uint16_t quantity);
void mbdiag_end(int result);
void mbdiag_tx(const uint8_t *data,size_t length);
void mbdiag_tx_done(int count,int status);
void mbdiag_rx(const uint8_t *data,size_t length,bool discarded);
void mbdiag_uart(int event,size_t length,bool timeout);
void mbdiag_flush(size_t bytes);
void mbdiag_frame(void);
void mbdiag_validate(const char *reason,int code);
void mbdiag_invalid(int internal_code);
/* Low-priority console only: emits one bounded line at a time. */
bool mbdiag_export_line(char *line,size_t capacity);
