# ===========================================================================
#  Command-line build for the STM32H723ZG-NUCLEO (STM32CubeIDE not required)
#
#  Uses the HAL, CMSIS, BSP, USB library, startup file and linker script of the
#  project as they are.
#
#    make            build  -> build/anc_panel.{elf,bin,hex}
#    make backup     read the firmware currently on the board into backup/
#    make flash      write to the board (st-flash); requires a backup
#    make flash-ocd  write to the board (openocd); requires a backup
#    make restore    write a backup back to the board   (choose: BACKUP=file)
#    make test       run anc_core.c on the host (Test/run.sh)
#    make clean
# ===========================================================================
TARGET  := anc_panel
BUILD   ?= build

PREFIX  ?= arm-none-eabi-
CC      := $(PREFIX)gcc
OBJCOPY := $(PREFIX)objcopy
SIZE    := $(PREFIX)size

# CPU caches: 0 = off, 1 = I-Cache, 2 = I-Cache + D-Cache.
# Measured block times: README.md. With 0 or 1 the block does NOT fit in the
# 0.67 ms budget.
CACHE   ?= 2

# --- same settings as the CubeIDE project (.cproject) ---
CPU     := -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard
DEFS    := -DUSE_HAL_DRIVER -DSTM32H723xx -DUSE_PWR_LDO_SUPPLY -DUSE_NUCLEO_64 -DANC_CACHE_MODE=$(CACHE)
OPT     ?= -O2
LDSCRIPT := STM32H723ZGTX_FLASH.ld

INCS := \
  -ICore/Inc \
  -IDrivers/STM32H7xx_HAL_Driver/Inc \
  -IDrivers/STM32H7xx_HAL_Driver/Inc/Legacy \
  -IDrivers/BSP/STM32H7xx_Nucleo \
  -IDrivers/CMSIS/Device/ST/STM32H7xx/Include \
  -IDrivers/CMSIS/Include \
  -IUSB_DEVICE/App \
  -IUSB_DEVICE/Target \
  -IMiddlewares/ST/STM32_USB_Device_Library/Core/Inc \
  -IMiddlewares/ST/STM32_USB_Device_Library/Class/CDC/Inc \
  -IMiddlewares/ST/ARM/DSP/Inc

C_SRCS := \
  $(wildcard Core/Src/*.c) \
  $(wildcard Drivers/STM32H7xx_HAL_Driver/Src/*.c) \
  Drivers/BSP/STM32H7xx_Nucleo/stm32h7xx_nucleo.c \
  $(wildcard USB_DEVICE/App/*.c) \
  $(wildcard USB_DEVICE/Target/*.c) \
  $(wildcard Middlewares/ST/STM32_USB_Device_Library/Core/Src/*.c) \
  $(wildcard Middlewares/ST/STM32_USB_Device_Library/Class/CDC/Src/*.c)
S_SRCS := Core/Startup/startup_stm32h723zgtx.s

OBJS := $(addprefix $(BUILD)/,$(C_SRCS:.c=.o)) $(addprefix $(BUILD)/,$(S_SRCS:.s=.o))
DEPS := $(OBJS:.o=.d)

CFLAGS  := $(CPU) $(DEFS) $(INCS) $(OPT) -g3 -std=gnu11 \
           -ffunction-sections -fdata-sections -fstack-usage \
           -Wall -Wno-unused-parameter -MMD -MP
ASFLAGS := $(CPU) -x assembler-with-cpp -g3
LDFLAGS := $(CPU) -T$(LDSCRIPT) --specs=nano.specs --specs=nosys.specs \
           -u _printf_float \
           -Wl,-Map=$(BUILD)/$(TARGET).map,--cref -Wl,--gc-sections -static \
           -Wl,--no-warn-rwx-segments \
           -LMiddlewares/ST/ARM/DSP/Lib \
           -Wl,--start-group -lc -lm -larm_cortexM7lfsp_math -Wl,--end-group

FLASH_ADDR := 0x08000000
FLASH_SIZE := 0x100000
BACKUP_DIR := backup
BACKUP     ?= $(lastword $(sort $(wildcard $(BACKUP_DIR)/board_*.bin)))

.PHONY: all clean flash flash-ocd backup restore test size probe

all: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).bin $(BUILD)/$(TARGET).hex size

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	@echo "  CC   $<"
	@$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.s
	@mkdir -p $(dir $@)
	@echo "  AS   $<"
	@$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJS) $(LDSCRIPT)
	@echo "  LD   $@"
	@$(CC) $(OBJS) $(LDFLAGS) -o $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	@$(OBJCOPY) -O binary $< $@

$(BUILD)/$(TARGET).hex: $(BUILD)/$(TARGET).elf
	@$(OBJCOPY) -O ihex $< $@

size: $(BUILD)/$(TARGET).elf
	@$(SIZE) $<

probe:
	st-info --probe 2>&1 | grep -v DEBUG

# A backup must exist BEFORE flashing (make backup).
flash: $(BUILD)/$(TARGET).bin
	@test -n "$(BACKUP)" || { echo "ERROR: no backup in $(BACKUP_DIR)/. Run 'make backup' first."; exit 1; }
	st-flash --reset write $< $(FLASH_ADDR)

flash-ocd: $(BUILD)/$(TARGET).elf
	@test -n "$(BACKUP)" || { echo "ERROR: no backup in $(BACKUP_DIR)/. Run 'make backup' first."; exit 1; }
	openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c "program $< verify reset exit"

backup:
	@mkdir -p $(BACKUP_DIR)
	st-flash read $(BACKUP_DIR)/board_$$(date +%F_%H%M%S).bin $(FLASH_ADDR) $(FLASH_SIZE)

restore:
	@test -n "$(BACKUP)" || { echo "ERROR: no backup found"; exit 1; }
	@echo "Restoring: $(BACKUP)"
	st-flash --reset write $(BACKUP) $(FLASH_ADDR)

test:
	./Test/run.sh -DANC_BOOT_AUTOSTART=1

clean:
	rm -rf $(BUILD)

-include $(DEPS)
