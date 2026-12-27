#
# Makefile for Shortcut FE.
#

obj-m += shortcut-fe.o

ifeq ($(SFE_SUPPORT_IPV6),)
SFE_SUPPORT_IPV6=y
endif
ifeq ($(SFE_SUPPORT_IPV6),y)
ccflags-y += -DSFE_SUPPORT_IPV6
obj-m += shortcut-fe-ipv6.o
endif

obj-m += shortcut-fe-cm.o

shortcut-fe-objs := \
	sfe_ipv4.o \
	sfe_pppoe.o

ifeq ($(SFE_SUPPORT_IPV6),y)
shortcut-fe-ipv6-objs := \
	sfe_ipv6.o
endif

shortcut-fe-cm-objs := \
	sfe_cm.o

ccflags-y += -Werror -Wall
