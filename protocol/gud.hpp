// SPDX-License-Identifier: MIT
// Portable include of the unmodified kernel header gud.h.
// All fields are little-endian; only little-endian machines are supported.
#pragma once
#include <bit>

#include <linux/types.h>

static_assert(std::endian::native == std::endian::little);

#ifndef BIT
#define BIT(n) (1u << (n))
#endif
#ifndef __packed
#define __packed  // packing comes from the pragma below, which MSVC understands too
#define GUD_HPP_UNDEF_PACKED
#endif
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4200)  // flexible array member
#endif
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"  // flexible array member
#endif
#pragma pack(push, 1)
#include "gud.h"
#pragma pack(pop)
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#ifdef GUD_HPP_UNDEF_PACKED
#undef __packed
#undef GUD_HPP_UNDEF_PACKED
#endif

static_assert(sizeof(gud_display_descriptor_req) == 30);
static_assert(sizeof(gud_display_mode_req) == 24);
static_assert(sizeof(gud_connector_descriptor_req) == 5);
static_assert(sizeof(gud_set_buffer_req) == 25);
