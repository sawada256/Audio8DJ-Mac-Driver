.PHONY: build test release install hwtest clean

PKG = dist/hnAudio8DJ-$(shell cat VERSION)-unsigned.pkg

# Driver, tools, app, and the installable pkg in dist/.
build:
	bash scripts/build.sh
	python3 scripts/package.py

# Unit and script tests; binaries go to build/tests.
test:
	$(MAKE) -C tests test

# Tests, build, then checks the pkg and ZIP.
release: test build
	python3 tests/package_test.py

# Installs the pkg from the last build; builds nothing (asks for the admin password).
install:
	@test -f "$(PKG)" || { echo "$(PKG) missing: run make build first"; exit 1; }
	@echo "installing $(PKG) (built $$(stat -f '%Sm' "$(PKG)"))"
	sudo installer -pkg "$(PKG)" -target /

# Self-test on the device: MIDI OUT->IN, out A 1/2->in C 5/6, out B 3/4->in D 7/8.
hwtest:
	bash tools/a8dj-selftest.sh

clean:
	rm -rf build dist
	$(MAKE) -C tests clean
