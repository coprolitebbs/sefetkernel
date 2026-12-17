/*
 * Copyright (C) 2026 SEFETOS by Dmitry H
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */


//sound_layer.c — реестр звуковых драйверов (Ring 0)
//ABI драйверов описан в drivers/include_drivers/driver_sound_layer.h
//
//  1. реестр snd_driver_t с внедрением ядерного рантайма (kmalloc/yield/
//     DMA-память/printf) и автопереключением активного драйвера по priority;
//  2. публикация активного драйвера в реестре менеджера drv_user.c под
//     алиасом "sound" — Ring 3 подключается через drv_open("sound"),
//     не зная, какое железо под ним (AC97, SB16, ...).
//     Драйверы, не отдающие user_api, в Ring 3 не попадают.
//
//Ядро клиентом звукового api не является, Ring 3 работает с драйвером напрямую через
//универсальные SND_UOP_* (см. userspace/include/uaudio.h).
//Операции pcm/mixer в snd_driver_t остаются как ядро-ABI на будущее (kernel-side потребители —
//kconsole-тесты и т.п.).
//Фолбэка-драйвера (как fbdrv у графики) пока нет:
//пока ни один звуковой драйвер не загружен, алиас "sound" не существует и drv_open("sound") возвращает DRV_ERR_NOTFOUND

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "drivers/include_drivers/driver_sound_layer.h"
#include "drivers/include_drivers/drv_config.h"
#include "include-kernel/sound_layer.h"
#include "include-kernel/kernel_heap.h"
#include "include-kernel/isr.h"
#include "include-kernel/lib.h"
#include "include-kernel/config.h"
#include "include-kernel/use_drivers.h"
#include "include-kernel/drv_user.h"

//реестр драйверов
#define SND_DRIVERS_MAX 8

static snd_driver_t *snd_registry[SND_DRIVERS_MAX];
static uint32_t snd_driver_count = 0;
static snd_driver_t *snd_active = 0;
static int snd_initialized = 0;

//Тики ядра (PIT 100 Гц) для драйверов — как kernel_get_ticks в usb-api
static uint32_t snd_layer_get_ticks(void)
{
    return tick_count;
}

//Внедрение ядерного рантайма

//Ядерная реализация drv_cfg_api_t:
//указатели прямо на config.c — сигнатуры совпадают с drv_config.h.
//Так любой звуковой драйвер читает свой config/drivers/<имя>.cfg, не имея собственного доступа к VFS
static const drv_cfg_api_t kernel_cfg_api =
{
    .version      = DRV_CFG_ABI_VERSION,
    .priv         = 0,
    .open         = cfg_open,
    .close        = cfg_close,
    .read_string  = cfg_read_string,
    .read_int     = cfg_read_int,
    .read_bool    = cfg_read_bool,
    .read_hex     = cfg_read_hex,
};

static void snd_inject_runtime(snd_driver_t *drv)
{
    if (!drv->malloc_ptr)    drv->malloc_ptr    = kmalloc;
    if (!drv->free_ptr)      drv->free_ptr      = kfree;
    if (!drv->yield_ptr)     drv->yield_ptr     = sys_yield;
    if (!drv->get_ticks_ptr) drv->get_ticks_ptr = snd_layer_get_ticks;
    //DMA-память: тот же путь, что и у USB-стека (uncached + wbinvd)
    if (!drv->dma_alloc_ptr) drv->dma_alloc_ptr = kernel_usb_dma_alloc;
    if (!drv->dma_free_ptr)  drv->dma_free_ptr  = kernel_usb_dma_free;

    //Универсальное конфигурирование: /config/drivers/<имя>.cfg
    if (!drv->cfg_api)       drv->cfg_api       = &kernel_cfg_api;
}

//Публикация активного драйвера под алиасом "sound" в реестре менеджера.
//Повторная регистрация того же имени обновляет запись (drv_user.c),
//поэтому смена активного драйвера просто переопределяет алиас.
//Драйвер без user_api алиас снимает: Универсального Ring 3-интерфейса нет.
//Драйвер с ненулевым debug1 (SND_DIAG_*: детект не прошел) алиас тоже
//не получает: Железа под ним нет, Ring 3 должен видеть живое устройство.
static void sound_layer_publish_active(void)
{
    if (snd_active && snd_active->user_api && snd_active->debug1 == SND_DIAG_OK)
        drv_user_register(SND_ACTIVE_NAME, DESCR_SOUND_DRIVER, DRV_ACL_USER, snd_active->user_api);
    else
        drv_user_unregister(SND_ACTIVE_NAME);
}

//Реестр драйверов

int sound_layer_register_driver(snd_driver_t *drv)
{
    //драйвер без pcm/mixer допустим, если отдаёт Ring 3 интерфейс
    if (!drv || (!drv->pcm && !drv->mixer && !drv->user_api)) return SND_ERR_BADARG;
    if (drv->version != SND_LAYER_ABI_VERSION)
    {
        if (drv->printf_ptr)
            drv->printf_ptr("SND: driver '%s' rejected, ABI %d != %d\n",
                            drv->name, (int)drv->version, SND_LAYER_ABI_VERSION);
        return SND_ERR_BADARG;
    }
    for (uint32_t i = 0; i < snd_driver_count; i++)
        if (snd_registry[i] == drv) return SND_ERR_BUSY;
    if (snd_driver_count >= SND_DRIVERS_MAX) return SND_ERR_NOMEM;

    //Внедряем рантайм и делаем late_init, драйвер читает свой /config/drivers/<имя>.cfg
    // через cfg_api и завершает детект — заполняет pcm/mixer/debug1/debug2/longname.
    //Только после этого решаем, годится ли драйвер в реестр
    snd_inject_runtime(drv);
    if (drv->late_init)
    {
        int lrc = drv->late_init(drv->priv);
        (void)lrc;   //успех/отказ драйвер выражает заполненностью pcm/mixer
    }
    if (!drv->pcm && !drv->mixer && !drv->user_api) return SND_ERR_BADARG;

    snd_registry[snd_driver_count++] = drv;

    //Драйвер с пользовательским ioctl-интерфейсом появляется в реестре
    //менеджера драйверов (drv_user.c) под своим именем:
    //Ring 3 может открыть конкретное железо через SYS_DRV_OPEN(drv->name) — в том
    //числе и драйвер с ненулевым debug1 (спросить карточку/диагностику)
    if (drv->user_api)
        drv_user_register(drv->name, DESCR_SOUND_DRIVER, DRV_ACL_USER, drv->user_api);

    //Автопереключение:
    //Нет активного, или новый не менее приоритетный и с найденным железом (debug1 == SND_DIAG_OK) — заодно
    //переопределяем алиас "sound".
    //Драйвер без железа регистрируется, но активным не становится
    if (drv->debug1 == SND_DIAG_OK &&
            (!snd_active || drv->priority >= snd_active->priority))
    {
        snd_active = drv;
        sound_layer_publish_active();
    }
    return SND_OK;
}

int sound_layer_unregister_driver(const char *name)
{
    for (uint32_t i = 0; i < snd_driver_count; i++)
    {
        if (strcmp(snd_registry[i]->name, name) == 0)
        {
            for (uint32_t j = i; j + 1 < snd_driver_count; j++)
                snd_registry[j] = snd_registry[j + 1];
            snd_driver_count--;
            //пересчёт активного: Старший по priority из оставшихся
            snd_active = 0;
            for (uint32_t k = 0; k < snd_driver_count; k++)
                if (!snd_active || snd_registry[k]->priority > snd_active->priority)
                    snd_active = snd_registry[k];
            //и из реестра Ring 3 тоже (имя + алиас активного)
            drv_user_unregister(name);
            sound_layer_publish_active();
            return SND_OK;
        }
    }
    return SND_ERR_NOTFOUND;
}

int sound_layer_activate_driver(const char *name)
{
    for (uint32_t i = 0; i < snd_driver_count; i++)
    {
        if (strcmp(snd_registry[i]->name, name) == 0)
        {
            snd_active = snd_registry[i];
            sound_layer_publish_active();
            return SND_OK;
        }
    }
    return SND_ERR_NOTFOUND;
}

snd_driver_t *sound_layer_get_active(void)
{
    return snd_active;
}
uint32_t sound_layer_get_driver_count(void)
{
    return snd_driver_count;
}

//Инициализация слоя

void init_sound_layer(void)
{
    if (snd_initialized) return;
    snd_initialized = 1;
    //Звуковых fallback-драйверов в ядре нет;
    //пока драйвер не зарегистрирован, алиас "sound" не существует и drv_open("sound")
    //вернёт DRV_ERR_NOTFOUND
}
