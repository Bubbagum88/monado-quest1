// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A small C++ base class to delete the copy/move constructors of a type.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 *
 * @ingroup aux_util
 */

#pragma once

namespace xrt::auxiliary::util {

/*!
 * A class which can be inherited to prevent accidental copies/moves
 * which would invalidate any pointers to sub-objects.
 *
 * @ingroup aux_util
 */
struct Pinned
{
protected:
	/*
	 * Mark constructor/destructor as "protected" and default,
	 * since this class is supposed to be a "trait" style object,
	 * not ever initialized on it's own.
	 */
	Pinned() = default;
	~Pinned() = default;

public:
	// Delete all copy/move constructors
	Pinned(const Pinned &) = delete;
	Pinned(Pinned &&) = delete;
	Pinned &
	operator=(const Pinned &) = delete;
	Pinned &
	operator=(Pinned &&) = delete;
};

} // namespace xrt::auxiliary::util
