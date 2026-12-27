#ifndef AAP_EXTENSION_H
#define AAP_EXTENSION_H

#include <stdint.h>
#include "hb_aap_shared.h"

int btlog_install(void);
int did_spoof_install(void);
typedef void (*aap_hook_prepare_fn)(void *previous, int chained, void *context);
int aap_chain_function_abs(uint32_t func, void *hook, void *tramp,
                           const void *stock, int stock_size,
                           aap_hook_prepare_fn prepare, void *context);
void btl_mark(const char *tag, uint32_t a, uint32_t b);
void hb_aap_init(void);
int hb_aap_poll(void);
hb_aap_state_t *hb_aap_shared_state(void);
void aap_le_attach(void *state);
void aap_le_poll(void);
void aap_le_set_key(const unsigned char *key16);
void aap_le_on_adv(unsigned dev, unsigned type, const volatile unsigned char *rpt);

#endif
