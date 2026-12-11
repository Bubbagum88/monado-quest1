// Copyright 2022, Magic Leap, Inc.
// Copyright 2020-2023, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  IPC message channel functions for Windows.
 * @author Julian Petrov <jpetrov@magicleap.com>
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @author Pete Black <pblack@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup ipc_shared
 */

#include "xrt/xrt_config_os.h"

#ifndef XRT_OS_WINDOWS
#error "This file is only for Windows"
#endif

#include "util/u_windows.h"
#include "util/u_logging.h"

#include "shared/ipc_utils.h"
#include "shared/ipc_protocol.h"
#include "shared/ipc_message_channel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>

#include <vector>


/*
 *
 * Logging
 *
 */

#define IPC_TRACE(d, ...) U_LOG_IFL_T(d->log_level, __VA_ARGS__)
#define IPC_DEBUG(d, ...) U_LOG_IFL_D(d->log_level, __VA_ARGS__)
#define IPC_INFO(d, ...) U_LOG_IFL_I(d->log_level, __VA_ARGS__)
#define IPC_WARN(d, ...) U_LOG_IFL_W(d->log_level, __VA_ARGS__)
#define IPC_ERROR(d, ...) U_LOG_IFL_E(d->log_level, __VA_ARGS__)


/*
 *
 * Helpers.
 *
 */

/*!
 * Handles go over the pipe as 64-bit values so 32- and 64-bit processes agree. Only the lower 32 bits are
 * significant between them, and sign-extending keeps INVALID_HANDLE_VALUE valid.
 */
static int64_t
handle_to_wire(HANDLE handle)
{
	return static_cast<int64_t>(reinterpret_cast<intptr_t>(handle));
}

//! Inverse of @ref handle_to_wire.
static HANDLE
handle_from_wire(int64_t wire)
{
	return reinterpret_cast<HANDLE>(static_cast<intptr_t>(wire));
}

//! DXGI handles are marked by an odd value and are passed as is, not duplicated.
static bool
is_dxgi_handle(HANDLE handle)
{
	return (reinterpret_cast<uintptr_t>(handle) & 1) != 0;
}

static HANDLE
open_client_process_dup_handle(struct ipc_message_channel *imc)
{
	DWORD flags;
	if (!GetNamedPipeInfo(imc->ipc_handle, &flags, NULL, NULL, NULL)) {
		DWORD err = GetLastError();
		IPC_ERROR(imc, "GetNamedPipeInfo(%p) failed: %lu %s", imc->ipc_handle, err, ipc_winerror(err));
		return NULL;
	}

	ULONG pid;
	if (flags & PIPE_SERVER_END) {
		if (!GetNamedPipeClientProcessId(imc->ipc_handle, &pid)) {
			DWORD err = GetLastError();
			IPC_ERROR(imc, "GetNamedPipeClientProcessId(%p) failed: %lu %s", imc->ipc_handle, err,
			          ipc_winerror(err));
			return NULL;
		}
	} else {
		// The server duplicates both ways, as an unelevated client can't open an elevated server.
		return GetCurrentProcess();
	}

	// Open as the client, so a wrong PID gives nothing the client couldn't open itself.
	if (!ImpersonateNamedPipeClient(imc->ipc_handle)) {
		DWORD err = GetLastError();
		IPC_ERROR(imc, "ImpersonateNamedPipeClient(%p) failed: %lu %s", imc->ipc_handle, err,
		          ipc_winerror(err));
		return NULL;
	}
	HANDLE h = OpenProcess(PROCESS_DUP_HANDLE, false, pid);
	DWORD err = GetLastError();
	if (!RevertToSelf()) {
		DWORD revert_err = GetLastError();
		IPC_ERROR(imc, "RevertToSelf failed: %lu %s", revert_err, ipc_winerror(revert_err));
		abort(); // Must not go on as the client.
	}
	if (!h) {
		IPC_ERROR(imc, "OpenProcess(PROCESS_DUP_HANDLE, pid %lu) failed: %lu %s", pid, err, ipc_winerror(err));
	}

	return h;
}

static void
close_handles(struct ipc_message_channel *imc, HANDLE process, const HANDLE *handles, uint32_t handle_count)
{
	for (uint32_t i = 0; i < handle_count; i++) {
		if (!is_dxgi_handle(handles[i]) &&
		    !DuplicateHandle(process, handles[i], NULL, NULL, 0, false, DUPLICATE_CLOSE_SOURCE)) {
			DWORD err = GetLastError();
			IPC_ERROR(imc, "Closing handle %p failed: %lu %s", handles[i], err, ipc_winerror(err));
		}
	}
}

static bool
duplicate_handles(struct ipc_message_channel *imc,
                  HANDLE from_process,
                  HANDLE to_process,
                  const HANDLE *handles,
                  HANDLE *out_handles,
                  uint32_t handle_count,
                  bool pass_odd)
{
	for (uint32_t i = 0; i < handle_count; i++) {
		HANDLE handle = handles[i];
		if (pass_odd && is_dxgi_handle(handle)) {
			out_handles[i] = handle;
		} else if (!DuplicateHandle(from_process, handle, to_process, &out_handles[i], 0, false,
		                            DUPLICATE_SAME_ACCESS)) {
			DWORD err = GetLastError();
			IPC_ERROR(imc, "DuplicateHandle(%p) failed: %lu %s", handle, err, ipc_winerror(err));
			close_handles(imc, to_process, out_handles, i);
			return false;
		}
	}
	return true;
}

static xrt_result_t
receive_handles(struct ipc_message_channel *imc,
                void *out_data,
                size_t size,
                HANDLE *out_handles,
                uint32_t handle_count,
                bool pass_odd)
{
	auto rc = ipc_receive(imc, out_data, size);
	if (rc != XRT_SUCCESS) {
		return rc;
	}
	if (!handle_count) {
		return ipc_receive(imc, out_handles, 0);
	}

	std::vector<int64_t> wire(handle_count);
	rc = ipc_receive(imc, wire.data(), wire.size() * sizeof(*wire.data()));
	if (rc != XRT_SUCCESS) {
		return rc;
	}
	for (uint32_t i = 0; i < handle_count; i++) {
		out_handles[i] = handle_from_wire(wire[i]);
	}

	HANDLE client_process = open_client_process_dup_handle(imc);
	if (!client_process) {
		return XRT_ERROR_IPC_FAILURE;
	}

	HANDLE current_process = GetCurrentProcess();
	if (client_process == current_process) {
		return XRT_SUCCESS;
	}

	bool ok =
	    duplicate_handles(imc, client_process, current_process, out_handles, out_handles, handle_count, pass_odd);
	CloseHandle(client_process);
	return ok ? XRT_SUCCESS : XRT_ERROR_IPC_FAILURE;
}


/*
 *
 * 'Exported' functions.
 *
 */

void
ipc_message_channel_close(struct ipc_message_channel *imc)
{
	if (imc->ipc_handle != INVALID_HANDLE_VALUE) {
		CloseHandle(imc->ipc_handle);
		imc->ipc_handle = INVALID_HANDLE_VALUE;
	}
}

xrt_result_t
ipc_send(struct ipc_message_channel *imc, const void *data, size_t size)
{
	DWORD len;
	if (!WriteFile(imc->ipc_handle, data, DWORD(size), &len, NULL)) {
		DWORD err = GetLastError();
		IPC_ERROR(imc, "WriteFile on pipe %p failed: %lu %s", imc->ipc_handle, err, ipc_winerror(err));
		return XRT_ERROR_IPC_FAILURE;
	}
	return XRT_SUCCESS;
}

xrt_result_t
ipc_receive(struct ipc_message_channel *imc, void *out_data, size_t size)
{
	DWORD len;
	if (!ReadFile(imc->ipc_handle, out_data, DWORD(size), &len, NULL)) {
		DWORD err = GetLastError();
		IPC_ERROR(imc, "ReadFile from pipe %p failed: %lu %s", imc->ipc_handle, err, ipc_winerror(err));
		return XRT_ERROR_IPC_FAILURE;
	}
	return XRT_SUCCESS;
}


/*
 *
 * Handle sending functions.
 *
 */

xrt_result_t
ipc_receive_handles(
    struct ipc_message_channel *imc, void *out_data, size_t size, HANDLE *out_handles, uint32_t handle_count)
{
	return receive_handles(imc, out_data, size, out_handles, handle_count, false);
}

xrt_result_t
ipc_send_handles(
    struct ipc_message_channel *imc, const void *data, size_t size, const HANDLE *handles, uint32_t handle_count)
{
	xrt_result_t xret = ipc_send(imc, data, size);
	if (xret != XRT_SUCCESS) {
		return xret;
	}

	if (!handle_count) {
		return ipc_send(imc, nullptr, 0);
	}

	HANDLE client_process = open_client_process_dup_handle(imc);
	if (!client_process) {
		return XRT_ERROR_IPC_FAILURE;
	}

	HANDLE current_process = GetCurrentProcess();
	bool duplicate = client_process != current_process;
	std::vector<HANDLE> copies(handles, handles + handle_count);
	if (duplicate &&
	    !duplicate_handles(imc, current_process, client_process, handles, copies.data(), handle_count, true)) {
		CloseHandle(client_process);
		return XRT_ERROR_IPC_FAILURE;
	}

	std::vector<int64_t> wire(handle_count);
	for (uint32_t i = 0; i < handle_count; i++) {
		wire[i] = handle_to_wire(copies[i]);
	}
	xret = ipc_send(imc, wire.data(), wire.size() * sizeof(*wire.data()));
	if (xret != XRT_SUCCESS && duplicate) {
		close_handles(imc, client_process, copies.data(), handle_count);
	}
	CloseHandle(client_process);
	return xret;
}


/*
 *
 * Typed handle functions.
 *
 */

xrt_result_t
ipc_receive_handles_shmem(struct ipc_message_channel *imc,
                          void *out_data,
                          size_t size,
                          xrt_shmem_handle_t *out_handles,
                          uint32_t handle_count)
{
	return ipc_receive_handles(imc, out_data, size, out_handles, handle_count);
}

xrt_result_t
ipc_send_handles_shmem(struct ipc_message_channel *imc,
                       const void *data,
                       size_t size,
                       const xrt_shmem_handle_t *handles,
                       uint32_t handle_count)
{
	return ipc_send_handles(imc, data, size, handles, handle_count);
}

xrt_result_t
ipc_receive_handles_graphics_sync(struct ipc_message_channel *imc,
                                  void *out_data,
                                  size_t size,
                                  xrt_graphics_sync_handle_t *out_handles,
                                  uint32_t handle_count)
{
	return ipc_receive_handles(imc, out_data, size, out_handles, handle_count);
}

xrt_result_t
ipc_send_handles_graphics_sync(struct ipc_message_channel *imc,
                               const void *data,
                               size_t size,
                               const xrt_graphics_sync_handle_t *handles,
                               uint32_t handle_count)
{
	return ipc_send_handles(imc, data, size, handles, handle_count);
}

xrt_result_t
ipc_receive_handles_graphics_buffer(struct ipc_message_channel *imc,
                                    void *out_data,
                                    size_t size,
                                    xrt_graphics_buffer_handle_t *out_handles,
                                    uint32_t handle_count)
{
	return receive_handles(imc, out_data, size, out_handles, handle_count, true);
}

xrt_result_t
ipc_send_handles_graphics_buffer(struct ipc_message_channel *imc,
                                 const void *data,
                                 size_t size,
                                 const xrt_graphics_buffer_handle_t *handles,
                                 uint32_t handle_count)
{
	return ipc_send_handles(imc, data, size, handles, handle_count);
}
