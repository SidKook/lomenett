all : flash

TARGET:=lomenett_ch32_power
TARGET_MCU?=CH32V003
EXTRA_CFLAGS+=-ffile-prefix-map=$(HOME)=~   # keep the home folder path out of the .elf

include ../../ch32fun/ch32fun.mk

flash : cv_flash
clean : cv_clean
