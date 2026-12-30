/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Just enough of the JieLi SDK to compile firmware/ui/t3_ui_minimal.c on a PC (see ui_render.c). */
#ifndef UI_STUB_TYPEDEF_H
#define UI_STUB_TYPEDEF_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int OS_SEM;
typedef int OS_MUTEX;
typedef int spinlock_t;
#define os_mutex_create(m)    ((void)(m))
#define os_mutex_pend(m, t)   ((void)(m))
#define os_mutex_post(m)      ((void)(m))
#define os_sem_create(s, n)   ((void)(s))
#define os_sem_pend(s, t)     ((void)(s))
#define os_sem_post(s)        ((void)(s))
#define os_sem_set(s, n)      ((void)(s))
#define spin_lock_init(l)     ((void)(l))
#define spin_lock(l)          ((void)(l))
#define spin_unlock(l)        ((void)(l))
#define task_create(f, p, n)  ((void)(f), 0)
void os_time_dly(int ticks);
struct lcd_interface {
    void (*init)(void *cfg);
    void (*set_draw_area)(u16 x0, u16 x1, u16 y0, u16 y1);
    void (*draw)(u8 *buf, u16 x0, u16 x1, u16 y0, u16 y1);
};
struct lcd_interface *lcd_get_hdl(void);
struct ui_stub_dbi { volatile int dbi_busy; int (*dbi_callback)(void *); };
extern struct ui_stub_dbi dbi_var;
struct ui_stub_vdocom { volatile u32 DPI_CON; };
extern struct ui_stub_vdocom ui_stub_vdocom;
#define JL_VDOCOM (&ui_stub_vdocom)
#endif
