# Use the same C++20 parser locally and on GitHub's Ubuntu runners.
CPPCHECK_REVISION := a49ebecab666e1a8db3341277cb72edaff372d60
CPPCHECK_PREFIX := $(abspath build/cppcheck/$(CPPCHECK_REVISION))
CPPCHECK ?= $(CPPCHECK_PREFIX)/bin/cppcheck
CPPCHECK_JOBS ?= 4

.PHONY: cppcheck
cppcheck: $(CPPCHECK)
	"$(CPPCHECK)" --version
	pkg-config --print-errors --exists libpipewire-0.3 libspa-0.2
	"$(CPPCHECK)" --std=c11 --error-exitcode=2 pipetune/src/effetune_backend_abi.c
	git ls-files -- 'pipetune/*.c' 'pipetune/*.cpp' 'pipetune-gtk/*.c' 'pipetune-gtk/*.cpp' \
	  ':!pipetune/src/effetune_backend_abi.c' | \
	  "$(CPPCHECK)" --file-list=- --std=c99 --std=c++20 --library=gtk \
	    --include="$$(pkg-config --variable=includedir libspa-0.2)/spa-0.2/spa/utils/list.h" \
	    --include="$$(pkg-config --variable=includedir libpipewire-0.3)/pipewire-0.3/pipewire/version.h" \
	    -Ipipetune/include -Ipipetune/src -Ipipetune/asset-preparation -Ipipetune-gtk/src \
	    -j "$(CPPCHECK_JOBS)" --error-exitcode=2

# Build Cppcheck 2.23.0 once without requiring a system-wide installation.
$(CPPCHECK_PREFIX)/bin/cppcheck:
	mkdir -p "$(CPPCHECK_PREFIX)/src"
	curl -fsSL --retry 3 "https://github.com/cppcheck-opensource/cppcheck/archive/$(CPPCHECK_REVISION).tar.gz" \
	  -o "$(CPPCHECK_PREFIX)/source.tar.gz"
	echo "f7b4f4d17c5b7e126e0ad07d3e84c0d04a62b48e9959a7b5db7ac4636d015d6e  $(CPPCHECK_PREFIX)/source.tar.gz" | sha256sum --check
	tar -xzf "$(CPPCHECK_PREFIX)/source.tar.gz" --strip-components=1 -C "$(CPPCHECK_PREFIX)/src"
	cmake -S "$(CPPCHECK_PREFIX)/src" -B "$(CPPCHECK_PREFIX)/build" \
	  -DCMAKE_BUILD_TYPE=Release -DUSE_MATCHCOMPILER=ON -DUSE_BOOST=Off -DCMAKE_INSTALL_PREFIX="$(CPPCHECK_PREFIX)"
	cmake --build "$(CPPCHECK_PREFIX)/build" --parallel "$(CPPCHECK_JOBS)"
	cmake --install "$(CPPCHECK_PREFIX)/build"
