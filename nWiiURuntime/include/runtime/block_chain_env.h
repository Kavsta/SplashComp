#pragma once

// Kept out of runtime/block_chain.h: every generated block includes that
// header, so a change here does not rebuild the generated program.
namespace nwii::runtime {
// NWIIU_BLOCK_CHAIN as the process will see it: `block_chain` (the variable)
// when set, else the row of the NWIIU_PROFILE `profile`. g_block_chain is
// initialised before main, possibly before the profile constructor in
// gx2_runtime.cpp has exported the profile rows (link order decides), so it
// cannot rely on that export.
bool block_chain_wanted(const char* block_chain, const char* profile);
} // namespace nwii::runtime
