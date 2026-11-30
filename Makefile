.PHONY: build test release install clean
PKG = dist/hnAudio8DJ-$(shell cat VERSION)-unsigned.pkg
# Driver, tools, app, and the installable pkg in dist/.
build:
	bash scripts/build.sh
	python3 scripts/package.py
test:
	$(MAKE) -C tests test
release: test build
	python3 tests/package_test.py
# Installs the pkg from the last build; builds nothing (asks for the admin password).
install:
	@test -f "$(PKG)" || { echo "$(PKG) missing: run make build first"; exit 1; }
	@echo "installing $(PKG) (built $$(stat -f '%Sm' "$(PKG)"))"
	sudo installer -pkg "$(PKG)" -target /
clean:
	rm -rf build dist
	$(MAKE) -C tests clean
