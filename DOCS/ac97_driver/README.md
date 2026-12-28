# Драйвер аудио AC'97 (drivers/ac97_driver)

`ac97.drv` — драйвер звукового контроллера AC'97 (Intel ICH0..ICH7).


## Тестированные конфигурации

| Машина | PCI ID | Примечание |
|---|---|---|
| QEMU (`-device AC97`) | 8086:2415 ICH0 | кодек готов сразу |
| Panasonic CF-18 | 8086:266E ICH6-M | кодек SigmaTel STAC9750/51 (SigmaTel C-Major Audio) |

Поиск контроллера — по **классу 0x0401** (Multimedia audio), без списков
PCI device ID: покрывает весь ряд ICHx. Для нестандартных машин порты
можно задать силой через `/config/drivers/ac97.cfg` (ключи `force_nam` /
`force_nabm`, оба обязательны — задан один, включается автодетект).

## Особенности реальных ICH4..ICH7

1. **PCI Power Management**: Ноутбучный BIOS может оставить аудио-функцию в D3hot — AC-link не тактируется, `GLOB_STA.BCS` висит как 1, кодек молчит, сколько ни делай cold reset.
   Первым делом через PM capability (cap ID 0x01) функция переводится в D0 (как `pci_set_power_state` в Linux/FreeBSD).
2. **PCR ненадёжен**: При включённом bus master на ICH4..7 `GLOB_STA.PCR` (primary codec ready) может не встать никогда, хотя кодек жив.
   Если PCI vendor == 8086 и линк жив (BCS=0), отсутствие PCR не фатально — решает проба vendor ID.
3. **BCS — индикатор «линк мёртв»** (`GLOB_STA` бит 27).
   Например, `GLOB_STA=0x0870000` — биты 20..22 это RO-биты возможностей чипа (норма), а BCS=1 значит, что бит-клок линка остановлен.
   Если BCS не снялся после всех схем ресета, пробы кодека бессмысленны — сразу сообщает результат `SND_DIAG_NOT_READY`.
4. **Cold reset — три схемы по очереди** (первая поднявшая линк выигрывает):
   (0) FreeBSD-стиль — линк включен, затем импульс COLD (как в Linux intel8x0);
   (1) datasheet-стиль — линк предварительно выключен (SHUT=1), COLD взводится при остановленном линке, затем линк включается — заводит машины, где BIOS оставил линк выключенным (проблема на CF-18);
   (2) SHUT-тоггл без сброса кодека.
5. **Кодеки без VRA** (STAC9750/51 CF-18): фиксированные 48 кГц. DMA на 48 кГц стерео идёт и играет, но `SND_UOP_SET_PARAMS(44100)` честно отклоняется (результат `DRV_ERR_UNSUPPORTED`).
   Бит `EACS.VRA` проверяется пробой записи регистра 2Ch (как `snd_ac97_determine_rates` в Linux);
   Ring 3 - клиенты обязаны откатываться на фактическую частоту из `ctl->rate`.

## Воспроизведение: zero-copy BDL-кольцо (Buffer Descriptor List)

DMA-регион из `kernel_usb_dma_alloc` (физически непрерывные страницы) делится на control-страницу (ctl + BDL) и 32 равных буфера (`AC97_NBUF = 32`, `AC97_BUF_FRAMES = 1024` кадров; стерео S16_LE — 4096 байт на буфер, моно — 2048) — они же слоты BDL (результат `AC97_BDL_OFF = 0x100`).

- Драйвер отдаёт всю структуру работы с Ring 3 через системный вызов `DRV_IOCTL_GET_SHARED`;
- программа пишет семплы прямо в кольцо и двигает `ctl->sw_pos`;
- `timer_poll` (IRQ0, 100 Гц в ядре, строго неблокирующий) двигает `ctl->hw_pos` по `CIV/PICB` контроллера и подкармливает контроллер, продлевая LVI при остановке DMA (`SR_DCH`);

Регистры NABM (BAR1): `PO_BDBAR 0x10` (база BDL), `PO_CIV 0x14`,
`PO_LVI 0x15`, `PO_SR 0x16`, `PO_PICB 0x18`, `PO_CR 0x1B`;
глобальные `GLOB_CNT 0x2C`, `GLOB_STA 0x30`, `CAS 0x34`.

## Многозадачность

- ioctl-операции выполняются в контексте задачи (CR3 задачи), могут спать
  (`yield_ptr`) и сериализуются busy-флагом (cli/sti test-and-set — драйвер исполняется в Ring 0);
- `timer_poll` — только чтение SR/CIV/PICB, обновление hw_pos, продление LVI;
  состояния STOPPED/RUNNING гейтируют его операции.


## Сборка

```
gcc  -m32 -march=i386 -ffreestanding -fno-common -fno-stack-protector
     -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-pie
     -c drivers/ac97_driver/ac97_driver.c -o bin/ac97_driver.o
nasm -f elf32 drivers/ac97_driver/ac97_start.asm -o bin/ac97_start.o
ld -m elf_i386 --no-warn-rwx-segments --emit-relocs -T drivers/userspace_driver.ld \
   bin/ac97_start.o bin/ac97_driver.o bin/drv_ports_io.o bin/dlib.o \
   -o bin/ac97.elf
```

Готовый `ac97.elf` укладывается в `/adrv/ac97.drv` образа ext2.

Справочная литература: Linux intel8x0, FreeBSD snd_ich, эмуляция QEMU,
Intel ICHx datasheet и спецификация AC'97 2.x.

# SefetOS
