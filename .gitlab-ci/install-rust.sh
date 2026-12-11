#!/usr/bin/env bash
# Copyright 2026, coolGi <remy.alipoursafari@collabora.com>
# SPDX-License-Identifier: BSL-1.0

command -v apt-cache > /dev/null
IS_DEBIAN=$((! $?))

debian_package_exists() {
  # Virtual packages return a status code 0 despite not existing.
  # So just check for output instead.
  apt-cache show $1 2> /dev/null | grep -q .
}

# Install rustup & its components
if ! command -v rustup > /dev/null; then
  if [[ $IS_DEBIAN -ne 0 ]] && debian_package_exists "rustup"; then
    apt-get install rustup
  else
    curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y
  fi
fi
rustup default stable

# Install corrosion for C(++) integration
if [[ $IS_DEBIAN -ne 0 ]]; then
  if debian_package_exists "corrosion"; then
    if ! dpkg -l corrosion > /dev/null 2>&1; then
      apt-get install corrosion
    fi
  else
    git clone https://github.com/corrosion-rs/corrosion.git

    cmake -Scorrosion -Bbuild -DCMAKE_BUILD_TYPE=Release
    cmake --build build --config Release

    cmake --install build --config Release
  fi
fi
