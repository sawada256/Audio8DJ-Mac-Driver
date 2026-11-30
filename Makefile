.PHONY: build test release install clean
build:
	bash scripts/build.sh
test:
	$(MAKE) -C tests test
release: test build
	python3 scripts/package.py
	python3 tests/package_test.py
# Builds, tests and installs the pkg on this Mac (asks for the admin password).
install: release
	sudo installer -pkg "dist/hnAudio8DJ-$$(cat VERSION)-unsigned.pkg" -target /
clean:
	rm -rf build dist
	$(MAKE) -C tests clean
