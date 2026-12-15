/*
 * Copyright (C) 2012-2026 SefetOS by Dmitry H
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

//uaudio.c — общая аудио-библиотека Ring 3 (см. userspace/include/uaudio.h).
//
//Работает с любым DESCR_SOUND_DRIVER, реализующим универсальные оп-коды
//SND_UOP_* и расшареное из драйвера кольцо snd_uctl_t.
//Драйвер ищется по алиасу "sound" (его публикует sound_layer.c для активного драйвера),
//при отсутствии алиаса — по известным именам железа
//
//Библиотека сознательно не знает про AC97/SB16:
//Подмена активного драйвера для программ прозрачна.
//Пример использования — userspace/examples/sine/sine.c.

#include "../include/ustd.h"
#include "../include/udrv.h"
#include "../include/uaudio.h"

static int         h    = -1;    //хэндл drv_open
static snd_uctl_t *ctl  = 0;    //control-страница (shared, uncached)
static uint8_t    *ring = 0;    //кольцо семплов

//Порядок подключения: алиас активного драйвера, затем известные имена.
static const char *const audio_names[] =
{
    SND_ACTIVE_NAME,
    "ac97",
    "sb16",
    "es1370",
    "pcspk",
};

static uint32_t u_min32(uint32_t a, uint32_t b)
{
    return (a < b) ? a : b;
}

//Свободное место кольца от текущего sw_pos (без блокировки)
static uint32_t audio_space(void)
{
    uint32_t rb    = ctl->ring_bytes;
    uint32_t ahead = ctl->sw_pos - ctl->hw_pos;   //беззнаково, wrap-safe
    if (ahead > rb) ahead = rb;
    return rb - ahead;
}

//Подключение к конкретному открытому драйверу:
//Валидация типа, расшареной памяти и живости железа
//0 = подключено (h/ctl/ring заполнены).
//Кандидат без железа (например ac97 на машине без контроллера) открывается успешно —
//драйвер регистрируется под своим именем даже без железа, но GET_SHARED у него откажет;
//вызывающий процесс обязан закрыть его и перейти к следующему имени, а не разваливаться целиком
static int audio_connect(int hh)
{
    //Проверяем, что это действительно звуковой драйвер с расшареной памятью
    drv_info_t di;
    if (drv_ioctl(hh, DRV_IOCTL_GET_INFO, &di, sizeof(di)) != 0 ||
        di.type != DESCR_SOUND_DRIVER)
        return DRV_ERR_NOTFOUND;
    if (!(di.flags & DRV_UF_MMAP))
        return DRV_ERR_UNSUPPORTED;               //PIO-драйвер без кольца (v1)

    drv_shared_map_t map;
    if (drv_ioctl(hh, DRV_IOCTL_GET_SHARED, &map, sizeof(map)) != 0)
        return DRV_ERR_STATE;                     //железа нет (или занято)

    snd_uctl_t *c = (snd_uctl_t *)map.user_va;
    if (c->magic != SND_UCTL_MAGIC || c->abi != SND_UCTL_ABI)
        return DRV_ERR_UNSUPPORTED;               //чужой/новый контракт
    if (!c->enabled)
        return DRV_ERR_STATE;                     //железа нет
    if (c->ring_bytes == 0 || c->buf_bytes == 0 ||
        c->ring_bytes % c->buf_bytes != 0)
        return DRV_ERR_UNSUPPORTED;               //битая геометрия кольца

    h    = hh;
    ctl  = c;
    ring = (uint8_t *)map.user_va + c->ring_off;
    return 0;
}

int audio_init(void)
{
    if (ctl) return 0;                            //уже подключены

    int rc_last = DRV_ERR_NOTFOUND;
    for (uint32_t i = 0; i < sizeof(audio_names) / sizeof(audio_names[0]); i++)
    {
        int hh = drv_open(audio_names[i]);
        if (hh < 0)
        {
            rc_last = hh;                         //имени нет в реестре
            continue;
        }
        int rc = audio_connect(hh);
        if (rc == 0) return 0;                    //подключились
        //Кандидат есть, но негоден (нет железа/контракта) — закрываем и пробуем следующее имя.
        rc_last = rc;
        drv_close(hh);
    }
    return rc_last;
}

void audio_shutdown(void)
{
    if (h < 0) return;
    if (ctl && ctl->state == SND_UST_RUNNING)
        drv_ioctl(h, SND_UOP_STOP, 0, 0);
    drv_close(h);
    h    = -1;
    ctl  = 0;
    ring = 0;
}

int audio_configure(uint32_t rate, uint32_t channels, uint32_t format)
{
    if (!ctl) return DRV_ERR_STATE;
    if (ctl->state == SND_UST_RUNNING)
    {
        int rc = audio_stop();
        if (rc) return rc;
    }
    snd_uparams_t p;
    p.rate     = rate;
    p.channels = channels;
    p.format   = format;
    int rc = drv_ioctl(h, SND_UOP_SET_PARAMS, &p, sizeof(p));
    if (rc) return rc;
    return drv_ioctl(h, SND_UOP_PREPARE, 0, 0);
}

int audio_start(void)
{
    if (!ctl) return DRV_ERR_STATE;
    return drv_ioctl(h, SND_UOP_START, 0, 0);
}

int audio_stop(void)
{
    if (!ctl) return DRV_ERR_STATE;
    return drv_ioctl(h, SND_UOP_STOP, 0, 0);
}

int audio_reserve(uint32_t bytes, void **ptr1, uint32_t *len1,
                  void **ptr2, uint32_t *len2)
{
    if (!ctl) return DRV_ERR_STATE;
    if (ptr1) *ptr1 = 0;
    if (len1) *len1 = 0;
    if (ptr2) *ptr2 = 0;
    if (len2) *len2 = 0;
    if (!bytes) return 0;

    uint32_t rb    = ctl->ring_bytes;
    uint32_t space = audio_space();
    uint32_t pos   = ctl->sw_pos % rb;

    //первый кусок: До конца кольца
    uint32_t l1 = rb - pos;
    if (l1 > space) l1 = space;
    if (l1 > bytes) l1 = bytes;
    if (ptr1) *ptr1 = ring + pos;
    if (len1) *len1 = l1;

    //второй кусок: С начала кольца, если первый уперся в конец
    if (l1 < bytes && space > l1)
    {
        uint32_t l2 = u_min32(bytes - l1, space - l1);
        if (ptr2) *ptr2 = ring;
        if (len2) *len2 = l2;
    }

    return (space >= bytes) ? 0 : DRV_ERR_BUSY;
}

void audio_commit(uint32_t bytes)
{
    if (!ctl || !bytes) return;
    //Данные уже записаны, теперь открываем их железу
    ctl->sw_pos = ctl->sw_pos + bytes;
}

int audio_wait(uint32_t bytes)
{
    if (!ctl) return DRV_ERR_STATE;
    if (bytes > ctl->ring_bytes) return DRV_ERR_BADARG;  //Такого места не будет никогда
    for (;;)
    {
        if (!ctl->enabled) return DRV_ERR_STATE;
        //Поток стоит, а места нет — ждать неоткуда (DMA не движется)
        if (ctl->state != SND_UST_RUNNING && audio_space() < bytes)
            return DRV_ERR_STATE;
        if (audio_space() >= bytes) return 0;
        yield();
    }
}

int audio_play(const void *data, uint32_t bytes)
{
    if (!ctl) return DRV_ERR_STATE;
    if (!data || !bytes) return DRV_ERR_BADARG;

    const uint8_t *src = (const uint8_t *)data;

    //Не даём DMA догнать запись вплотную, иначе на границе буфера возможны щелчки/underrun
    uint32_t rb      = ctl->ring_bytes;
    uint32_t margin  = 2 * ctl->buf_bytes;
    uint32_t usable  = (rb > margin) ? (rb - margin) : (rb / 2);

    while (bytes)
    {
        uint32_t chunk = u_min32(bytes, usable);
        int rc = audio_wait(chunk);
        if (rc) return rc;

        void    *p1, *p2;
        uint32_t l1, l2;
        rc = audio_reserve(chunk, &p1, &l1, &p2, &l2);
        if (rc && !l1 && !l2) return rc;

        uint32_t committed = 0;
        for (uint32_t i = 0; i < l1; i++) ((uint8_t *)p1)[i] = *src++;
        committed += l1;
        for (uint32_t i = 0; i < l2; i++) ((uint8_t *)p2)[i] = *src++;
        committed += l2;

        audio_commit(committed);
        bytes -= committed;
    }
    return 0;
}

int audio_drain(void)
{
    if (!ctl) return DRV_ERR_STATE;

    //Железо доигрывает до границы последнего полного буфера:
    //hw_pos двигается буферами, хвост меньше buf_bytes он не сыграет
    uint32_t target = (ctl->sw_pos / ctl->buf_bytes) * ctl->buf_bytes;
    uint32_t last_hw = ctl->hw_pos;
    uint32_t last_prog = get_ticks();
    for (;;)
    {
        uint32_t hw = ctl->hw_pos;
        if (hw >= target) return 0;
        if (!ctl->enabled || ctl->state != SND_UST_RUNNING)
            return DRV_ERR_STATE;
        //Застил:
        //Позиция железа стоит при живом потоке — не виснем навечно
        //(те же 1.5 с, что и в wait_drain из sine: тики 100 Гц)
        uint32_t now = get_ticks();
        if (hw != last_hw)
        {
            last_hw   = hw;
            last_prog = now;
        }
        else if (now - last_prog >= 150)
        {
            return DRV_ERR_STATE;
        }
        yield();
    }
}

uint32_t audio_latency_bytes(void)
{
    if (!ctl) return 0;
    return ctl->sw_pos - ctl->hw_pos;
}

int audio_volume(uint32_t channel, uint8_t left, uint8_t right)
{
    if (!ctl) return DRV_ERR_STATE;
    snd_uvolume_t v;
    v.channel = channel;
    v.left    = left;
    v.right   = right;
    return drv_ioctl(h, SND_UOP_SET_VOLUME, &v, sizeof(v));
}

int audio_get_volume(uint32_t channel, uint8_t *left, uint8_t *right)
{
    if (!ctl) return DRV_ERR_STATE;
    snd_uvolume_t v;
    v.channel = channel;
    v.left    = 0;
    v.right   = 0;
    int rc = drv_ioctl(h, SND_UOP_GET_VOLUME, &v, sizeof(v));
    if (rc == 0 && left)  *left  = v.left;
    if (rc == 0 && right) *right = v.right;
    return rc;
}

int audio_mute(uint32_t channel, int mute)
{
    if (!ctl) return DRV_ERR_STATE;
    snd_umute_t m;
    m.channel = channel;
    m.mute    = mute;
    return drv_ioctl(h, SND_UOP_SET_MUTE, &m, sizeof(m));
}

int audio_get_mute(uint32_t channel, int *mute)
{
    if (!ctl) return DRV_ERR_STATE;
    snd_umute_t m;
    m.channel = channel;
    m.mute    = 0;
    int rc = drv_ioctl(h, SND_UOP_GET_MUTE, &m, sizeof(m));
    if (rc == 0 && mute) *mute = (int)m.mute;
    return rc;
}

snd_uctl_t *audio_ctl(void)
{
    return ctl;
}

uint8_t *audio_ring(void)
{
    return ring;
}

uint32_t audio_frame_bytes(void)
{
    if (!ctl) return 0;
    //Кадр = каналы * байт на сэмпл: S16_LE — 2 байта, U8/S8 — 1 байт
    //(с лестницы деградации формат потока может быть и 8-битным)
    uint32_t sample_bytes = (ctl->format == SND_FMT_S16_LE) ? 2u : 1u;
    return ctl->channels * sample_bytes;
}
