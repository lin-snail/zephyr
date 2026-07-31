/* SPDX-License-Identifier: Apache-2.0 */

#include "ceva_sidechannel.hpp"

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>

CevaSidechannel::CevaSidechannel(const device *uart) : uart_(uart)
{
}

bool CevaSidechannel::ready() const
{
	return device_is_ready(uart_);
}

void CevaSidechannel::send_line(const char *line) const
{
	for (const char *cursor = line; *cursor != '\0'; ++cursor) {
		uart_poll_out(uart_, static_cast<unsigned char>(*cursor));
	}
	uart_poll_out(uart_, '\n');
}

bool CevaSidechannel::receive_line(char *line, size_t capacity) const
{
	size_t length = 0;

	if (capacity == 0U) {
		return false;
	}

	while (true) {
		unsigned char byte;

		if (uart_poll_in(uart_, &byte) != 0) {
			k_yield();
			continue;
		}
		if (byte == '\r') {
			continue;
		}
		if (byte == '\n') {
			if (length == 0U) {
				continue;
			}
			line[length] = '\0';
			return true;
		}
		if (byte < 0x20U || byte > 0x7eU) {
			continue;
		}
		if (length + 1U < capacity) {
			line[length++] = static_cast<char>(byte);
		}
	}
}

bool CevaSidechannel::drain_into_line_(char *out, size_t capacity)
{
	unsigned char byte;

	if (capacity == 0U) {
		return false;
	}

	/* Consume every byte the RX FIFO currently holds, but stop (and return a
	 * completed line) at the first newline so any bytes after it stay buffered
	 * for the next call. Non-blocking: returns as soon as the FIFO is empty. */
	while (uart_poll_in(uart_, &byte) == 0) {
		if (byte == '\r') {
			continue;
		}
		if (byte == '\n') {
			if (rx_len_ == 0U) {
				continue;
			}
			size_t copy_len = (rx_len_ < capacity - 1U) ? rx_len_ : (capacity - 1U);
			memcpy(out, rx_buf_, copy_len);
			out[copy_len] = '\0';
			rx_len_ = 0U;
			return true;
		}
		if (byte < 0x20U || byte > 0x7eU) {
			continue;
		}
		if (rx_len_ < sizeof(rx_buf_)) {
			rx_buf_[rx_len_++] = static_cast<char>(byte);
		}
	}
	return false;
}

bool CevaSidechannel::try_receive_line(char *line, size_t capacity)
{
	return drain_into_line_(line, capacity);
}

bool CevaSidechannel::receive_line_timeout(char *line, size_t capacity, int32_t timeout_ms)
{
	int64_t deadline = k_uptime_get() + timeout_ms;

	while (k_uptime_get() <= deadline) {
		if (drain_into_line_(line, capacity)) {
			return true;
		}
		k_yield();
	}
	return false;
}
