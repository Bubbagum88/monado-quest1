// Copyright 2026, UltraDev.
// SPDX-License-Identifier: BSL-1.0

#[cfg(feature = "bindgen")]
mod bindings;
#[cfg(feature = "bindgen")]
pub use bindings::generate_bindings;

#[cfg(feature = "cfgs")]
mod cfgs;
#[cfg(feature = "cfgs")]
pub use cfgs::emit_cfgs;
