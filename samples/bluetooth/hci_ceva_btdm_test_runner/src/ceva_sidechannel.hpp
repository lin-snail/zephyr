/* SPDX-License-Identifier: Apache-2.0 */

#ifndef CEVA_SIDECHANNEL_HPP_
#define CEVA_SIDECHANNEL_HPP_

#include <stddef.h>
#include <stdint.h>

struct device;

class CevaSidechannel {
public:
	explicit CevaSidechannel(const device *uart);

	bool ready() const;
	void send_line(const char *line) const;
	/* Blocking receive: polls until a complete newline-terminated line arrives.
	 * Used by the one-shot role handshake; left byte-for-byte unchanged so the
	 * single-case mode (the v3-verified connect/disconnect/cancel_connect runs)
	 * cannot regress. Blocks indefinitely. */
	bool receive_line(char *line, size_t capacity) const;

	/* ---- RUN_ALL-only primitives (never called in single-case mode) ---- */

	/* Non-blocking line receive: returns true only when a complete
	 * (newline-terminated) line is already available in the UART RX FIFO. Bytes
	 * of a half-arrived line are accumulated in an internal buffer, so polling
	 * this from a tight loop (e.g. the slave notify loop) never loses a partial
	 * line. Used by the slave to detect the master's per-case DONE without
	 * blocking the notify cadence. */
	bool try_receive_line(char *line, size_t capacity);

	/* Blocking receive bounded by timeout_ms: returns false if no complete line
	 * arrives in time. Lets the RUN_ALL bidirectional barrier escape a dead or
	 * unresponsive peer instead of wedging the orchestrator forever (unlike
	 * receive_line above, which blocks indefinitely). */
	bool receive_line_timeout(char *line, size_t capacity, int32_t timeout_ms);

private:
	/* Drains whatever bytes the UART RX FIFO currently holds into rx_buf_ and,
	 * once a newline lands, copies the completed line to `out` and returns true.
	 * Returns false if the FIFO empties before a newline (the partial bytes stay
	 * buffered for the next call). Non-blocking; completes at most one line. */
	bool drain_into_line_(char *out, size_t capacity);

	const device *uart_;
	char rx_buf_[80];
	size_t rx_len_ = 0;
};

#endif
