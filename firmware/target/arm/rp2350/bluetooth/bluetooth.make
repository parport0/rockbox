#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#

# Builds the Bluetooth support. Only used with the configure option --bluetooth.
#
# These parts are not in the Rockbox repository. They come from a pico-sdk, and
# they have their own licenses:
# - BTstack, the Bluetooth library
# - cyw43-driver, the driver for the radio chip
# - the firmware for the radio chip

BT_DIR   := $(FIRMDIR)/target/arm/rp2350/bluetooth
BT_BUILD := $(BUILDDIR)/bluetooth
BT_LIB   := $(BUILDDIR)/lib/libbluetooth.a

BT_STACK := lib/btstack/src
BT_SBC   := lib/btstack/3rd-party/bluedroid/encoder
BT_CYW43 := lib/cyw43-driver
BT_PICO  := src/rp2_common/pico_cyw43_driver

BT_SDK_SRC := \
	$(addprefix $(BT_STACK)/, \
		btstack_linked_list.c btstack_memory.c btstack_memory_pool.c \
		btstack_run_loop.c btstack_run_loop_base.c btstack_util.c \
		hci.c hci_cmd.c hci_dump.c hci_event.c l2cap.c l2cap_signaling.c \
		btstack_crypto.c ad_parser.c) \
	$(addprefix $(BT_STACK)/classic/, \
		a2dp.c a2dp_source.c avdtp.c avdtp_acceptor.c avdtp_initiator.c \
		avdtp_source.c avdtp_util.c avrcp.c avrcp_controller.c \
		avrcp_target.c btstack_sbc_bluedroid.c sdp_client.c \
		sdp_server.c sdp_util.c) \
	$(addprefix $(BT_SBC)/srce/, \
		sbc_analysis.c sbc_dct.c sbc_dct_coeffs.c sbc_enc_bit_alloc_mono.c \
		sbc_enc_bit_alloc_ste.c sbc_enc_coeffs.c sbc_encoder.c sbc_packing.c) \
	$(BT_CYW43)/src/cyw43_ctrl.c \
	$(BT_CYW43)/src/cyw43_ll.c \
	$(BT_PICO)/btstack_chipset_cyw43.c \
	$(BT_PICO)/btstack_hci_transport_cyw43.c \
	$(BT_PICO)/cybt_shared_bus/cybt_shared_bus.c \
	$(BT_PICO)/cybt_shared_bus/cybt_shared_bus_driver.c

BT_OWN_SRC := bt-source.c cyw43-rp2350.c

BT_SDK_OBJ := $(BT_SDK_SRC:%.c=$(BT_BUILD)/sdk/%.o)
BT_OWN_OBJ := $(BT_OWN_SRC:%.c=$(BT_BUILD)/%.o)

BT_INCLUDES := -I$(BT_DIR)/shim -I$(BT_DIR) \
	-I$(PICO_SDK)/$(BT_STACK) \
	-I$(PICO_SDK)/$(BT_SBC)/include \
	-I$(PICO_SDK)/$(BT_SBC)/../decoder/include \
	-I$(PICO_SDK)/lib/btstack/3rd-party/yxml \
	-I$(PICO_SDK)/$(BT_CYW43)/src \
	-I$(PICO_SDK)/$(BT_CYW43)/firmware \
	-I$(PICO_SDK)/$(BT_PICO)/include \
	-I$(PICO_SDK)/$(BT_PICO)/cybt_shared_bus

BT_FLAGS = $(BT_INCLUDES) $(CFLAGS) -ffunction-sections -fdata-sections -Wno-undef

# The SBC encoder uses about 10% of the CPU time, so optimize it for speed

$(BT_BUILD)/sdk/$(BT_SBC)/%.o: BT_SDK_FLAGS := -O2

$(BT_BUILD)/sdk/%.o: $(PICO_SDK)/%.c $(BT_DIR)/btstack_config.h $(BT_DIR)/cyw43_configport.h $(BT_DIR)/bt-port.h
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,CC $(<F))$(CC) $(BT_FLAGS) -w $(BT_SDK_FLAGS) -c $< -o $@

# Correct a bug of BTstack in a copy of the file. When a button on the
# headphones is released, BTstack in pico-sdk 2.3.1 answers with "pressed"
# instead of "released". Some headphones then repeat the release without end and
# do not send other buttons. If BTstack does not have the bug, nothing changes.
$(BT_BUILD)/avrcp_target.c: $(PICO_SDK)/$(BT_STACK)/classic/avrcp_target.c
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)sed 's/\(avrcp_target_pass_through_response(connection->avrcp_cid, [A-Z_]*, \)operation_id,/\1(avrcp_operation_id_t) operation,/' $< > $@

$(BT_BUILD)/sdk/$(BT_STACK)/classic/avrcp_target.o: $(BT_BUILD)/avrcp_target.c $(BT_DIR)/btstack_config.h
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,CC $(<F))$(CC) $(BT_FLAGS) -w -c $< -o $@

$(BT_BUILD)/%.o: $(BT_DIR)/%.c $(BT_DIR)/btstack_config.h $(BT_DIR)/cyw43_configport.h $(BT_DIR)/bt-port.h
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,CC $(subst $(ROOTDIR)/,,$<))$(CC) $(BT_FLAGS) -c $< -o $@

$(BT_LIB): $(BT_OWN_OBJ) $(BT_SDK_OBJ)
	$(SILENT)$(shell rm -f $@)
	$(call PRINTS,AR $(@F))$(AR) rcs $@ $^ >/dev/null

# Each of the two libraries uses functions of the other one. So the linker must
# search them more than once.
CORE_LIBS += $(BT_LIB) $(FIRMLIB)
CORE_GCSECTIONS := yes
CLEANOBJS += $(BT_BUILD)
