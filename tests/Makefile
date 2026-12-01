# pack_test : byte-exact check of the OUT encoder against vectors captured from
#             the genuine Windows driver while it was actually playing audio.
# midi_test : the MIDI byte-stream parser, fed the exact chunking the hardware
#             produces over the MIDI loopback cable.

# Binaries go to build/, which git ignores.
B = ../build/tests

all: test

$(B):
	mkdir -p $@

$(B)/pack_test: pack_test.c ../plugin/sample_convert.h | $(B)
	$(CC) -O2 -Wall -Wextra -o $@ pack_test.c

$(B)/midi_test: midi_test.c ../plugin/midi_parser_inc.h | $(B)
	$(CC) -O2 -Wall -Wextra -I../plugin -o $@ midi_test.c

$(B)/lifecycle_test: lifecycle_test.c ../plugin/Audio8DJ.c ../plugin/usb_engine.h ../plugin/a8dj_control.h | $(B)
	$(CC) -O2 -Wall -Wextra -Werror -framework CoreAudio -framework CoreFoundation -o $@ lifecycle_test.c

$(B)/usb_lifecycle_test: ../firmware/audio8dj_firmware.h usb_lifecycle_test.c ../plugin/usb_engine.c ../plugin/device_link_inc.h ../plugin/a8dj_control.h ../plugin/sample_convert.h ../plugin/midi.c ../plugin/audio_ring.h ../plugin/midi_fifo.h ../plugin/status_file.h | $(B)
	$(CC) -O2 -Wall -Wextra -Werror -framework CoreAudio -framework CoreFoundation -framework IOKit -o $@ usb_lifecycle_test.c ../plugin/midi.c

$(B)/audio_ring_test: audio_ring_test.c ../plugin/audio_ring.h | $(B)
	$(CC) -O2 -Wall -Wextra -Werror -o $@ audio_ring_test.c

$(B)/midi_transport_test: midi_transport_test.c ../plugin/midi_fifo.h ../plugin/midi_queue.h ../plugin/status_file.h | $(B)
	$(CC) -O2 -Wall -Wextra -Werror -o $@ midi_transport_test.c

$(B)/device_name_test: device_name_test.c ../plugin/device_name_inc.h | $(B)
	$(CC) -O2 -Wall -Wextra -Werror -I../plugin -o $@ device_name_test.c

$(B)/control_test: control_test.c ../plugin/a8dj_control.h | $(B)
	$(CC) -O2 -Wall -Wextra -Werror -I../plugin -o $@ control_test.c

$(B)/config_file_test: config_file_test.swift ../app/Sources/ConfigFile.swift | $(B)
	swiftc -swift-version 5 -parse-as-library -O -o $@ config_file_test.swift ../app/Sources/ConfigFile.swift

$(B)/localization_test: localization_test.swift ../app/Sources/Localization.swift $(wildcard ../app/Sources/*.swift ../app/Resources/*.lproj/Localizable.strings) | $(B)
	swiftc -swift-version 5 -parse-as-library -O -o $@ localization_test.swift ../app/Sources/Localization.swift

$(B)/driver_client_test: driver_client_test.swift ../app/Sources/DriverClient.swift ../app/Sources/Localization.swift | $(B)
	swiftc -swift-version 5 -parse-as-library -O -o $@ driver_client_test.swift ../app/Sources/DriverClient.swift ../app/Sources/Localization.swift

test: $(addprefix $(B)/,control_test device_name_test config_file_test localization_test driver_client_test pack_test midi_test lifecycle_test usb_lifecycle_test audio_ring_test midi_transport_test)
	$(B)/control_test
	$(B)/device_name_test
	$(B)/config_file_test
	$(B)/localization_test
	$(B)/driver_client_test
	$(B)/pack_test
	@echo
	$(B)/midi_test
	$(B)/lifecycle_test
	$(B)/usb_lifecycle_test
	$(B)/audio_ring_test
	$(B)/midi_transport_test
	bash conflict_test.sh
	bash selftest_test.sh
	bash ctl_name_test.sh

clean:
	rm -rf $(B)

.PHONY: all test clean
