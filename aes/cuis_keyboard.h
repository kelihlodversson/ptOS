/* Keyboard stream and focus policy. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef CUIS_KEYBOARD_H
#define CUIS_KEYBOARD_H

#include "portab.h"

struct cuis_client;
struct cuis_client *cuis_keyboard_context(ULONG handle);
void cuis_keyboard_init(void);
void cuis_keyboard_focus(struct cuis_client *client, BOOL console);
void cuis_keyboard_retire(struct cuis_client *client);
ULONG cuis_keyboard_pointer_modifiers(void); /* Input IRQs excluded. */

#endif
