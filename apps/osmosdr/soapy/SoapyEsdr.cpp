/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * SoapySDR module for the osmosdr app's protocol (esdr_proto.h), so GNU
 * Radio (gr-soapy), gqrx and SoapySDRUtil can use the board directly. Two
 * links: USB (the osmosdr app, found over libusb: vendor requests and bulk
 * blocks as tools/esdr_usb.c) and serial (the osmosdr (serial variant) app, selected
 * with port=/dev/...: the same requests as frames on a byte stream). Half
 * duplex: activating one direction stops the other.
 *
 * A third link, VRT, is the ESP32-S31 receive-only image's VITA 49.2 receive stream over UDP
 * (vrt=<address>[:port], see VrtLink below): the vendor requests become VITA command packets and the
 * data packets are repacked as receive blocks, so everything after the link is shared.
 *
 * Stream argument trigger=<ratio> (a radio with ESDR_MODE_TRIGGER: the WHY2025 badge's C6):
 * the receive stream carries triggered snapshots instead, each ESDR_TRIG_SAMPLES at 80 MS/s
 * around a burst ratio times the quiet power, one after another (post=<samples> after the
 * trigger, default half); the sample rate setting does not apply.
 *
 * Build (CMakeLists.txt next to this file):
 *   cmake -B build && cmake --build build
 * then point SOAPY_SDR_PLUGIN_PATH at build/ (or install it into SoapySDR's
 * module directory).
 */

#include <SoapySDR/Device.hpp>
#include <SoapySDR/Registry.hpp>
#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Errors.hpp>

#include <libusb.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sched.h>
#include <sys/uio.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#include <esp_sdr/esdr_proto.h>
#include "vrt_wire.h"
#include <esp_sdr/esdr_link.h>

/* The transmit stream's session, credit and pacing core, plain C (apps/vrt_49_2/tools). */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "tx_core.h"
#pragma GCC diagnostic pop

#define ESDR_VID 0x2fe3
#define ESDR_PID 0x0005

namespace {

/* Device handle plus the endpoints and serial, found once at enumeration or open. */
struct UsbEsdr {
	libusb_device_handle *h = nullptr;
	/* The vendor interface: 0 on osmosdr's own image, another under multiapp. */
	int iface = 0;
	uint8_t ep_in = 0, ep_out = 0;
	std::string serial;
};

bool openByCriteria(libusb_context *ctx, const std::string &wantSerial, UsbEsdr &out)
{
	libusb_device **list;
	ssize_t n = libusb_get_device_list(ctx, &list);
	bool found = false;

	for (ssize_t i = 0; i < n && !found; i++) {
		libusb_device_descriptor dd;
		libusb_device_handle *h;
		libusb_config_descriptor *cfg;
		char sn[64] = "";

		if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != ESDR_VID ||
		    dd.idProduct != ESDR_PID) {
			continue;
		}
		if (libusb_open(list[i], &h) != 0) {
			continue;
		}
		if (dd.iSerialNumber != 0) {
			libusb_get_string_descriptor_ascii(h, dd.iSerialNumber, (unsigned char *)sn,
							   sizeof(sn));
		}
		if (!wantSerial.empty() && wantSerial != sn) {
			libusb_close(h);
			continue;
		}
		if (libusb_get_active_config_descriptor(list[i], &cfg) != 0) {
			libusb_close(h);
			continue;
		}
		for (int k = 0; k < cfg->bNumInterfaces && !found; k++) {
			const libusb_interface_descriptor *id = &cfg->interface[k].altsetting[0];

			if (id->bInterfaceClass != LIBUSB_CLASS_VENDOR_SPEC || id->bNumEndpoints != 2) {
				continue;
			}
			if (libusb_claim_interface(h, id->bInterfaceNumber) != 0) {
				continue;
			}
			for (int e = 0; e < 2; e++) {
				uint8_t a = id->endpoint[e].bEndpointAddress;

				if (a & LIBUSB_ENDPOINT_IN) {
					out.ep_in = a;
				} else {
					out.ep_out = a;
				}
			}
			out.h = h;
			out.iface = id->bInterfaceNumber;
			out.serial = sn;
			found = true;
		}
		libusb_free_config_descriptor(cfg);
		if (!found) {
			libusb_close(h);
		}
	}
	libusb_free_device_list(list, 1);
	return found;
}

/* Receive-side ring of converted samples, written by the USB callback thread. */
class SampleRing {
public:
	void reset(size_t itemBytes, double rateHz)
	{
		std::lock_guard<std::mutex> g(m_);
		itemBytes_ = itemBytes;
		capacity_ = std::max(MIN_CAPACITY, (size_t)(rateHz * BACKLOG_S));
		buf_.assign(capacity_ * itemBytes, 0);
		head_ = tail_ = 0;
		overflowed_ = false;
		dropped_ = 0;
	}

	/* Samples went that the ring never held: the next read that returns any says so. */
	void flagLoss(void)
	{
		std::lock_guard<std::mutex> g(m_);
		overflowed_ = true;
	}

	/* Items dropped because the reader fell behind, since the last reset. */
	uint64_t dropped(void)
	{
		std::lock_guard<std::mutex> g(m_);
		return dropped_;
	}

	/* Appends n items (dropping the oldest on overflow, flagged for the next read). */
	void push(const uint8_t *data, size_t n)
	{
		std::lock_guard<std::mutex> g(m_);
		for (size_t done = 0; done < n;) {
			size_t at = head_ % capacity_;
			size_t k = std::min(n - done, capacity_ - at);

			std::memcpy(&buf_[at * itemBytes_], data + done * itemBytes_, k * itemBytes_);
			head_ += k;
			done += k;
		}
		if (head_ - tail_ > capacity_) {
			dropped_ += head_ - tail_ - capacity_;
			tail_ = head_ - capacity_;
			overflowed_ = true;
		}
		cv_.notify_one();
	}

	/* Copies at most n items into out; returns how many, and whether an overflow happened since. */
	size_t pop(uint8_t *out, size_t n, int timeoutUs, bool &overflow)
	{
		std::unique_lock<std::mutex> lk(m_);
		if (head_ == tail_) {
			cv_.wait_for(lk, std::chrono::microseconds(timeoutUs),
				    [&] { return head_ != tail_; });
		}
		size_t avail = head_ - tail_;
		size_t k = std::min(avail, n);

		for (size_t done = 0; done < k;) {
			size_t at = tail_ % capacity_;
			size_t m = std::min(k - done, capacity_ - at);

			std::memcpy(out + done * itemBytes_, &buf_[at * itemBytes_], m * itemBytes_);
			tail_ += m;
			done += m;
		}
		/* An empty read is a timeout, with no flags to carry this: it stays for the next. */
		overflow = overflowed_ && k > 0;
		if (k > 0) {
			overflowed_ = false;
		}
		return k;
	}

private:
	/* About 1 s at 250 kS/s: more only adds latency when the reader lags. */
	static constexpr size_t MIN_CAPACITY = 1u << 18; /* items */
	/* At high speed a burst of a reader's lag is the same time, not the same items. */
	static constexpr double BACKLOG_S = 0.1;
	size_t capacity_ = MIN_CAPACITY;
	std::mutex m_;
	std::condition_variable cv_;
	std::vector<uint8_t> buf_;
	size_t itemBytes_ = 2;
	uint64_t head_ = 0, tail_ = 0, dropped_ = 0;
	bool overflowed_ = false;
};

/* Requests and sample transport: USB (osmosdr) or a serial byte stream (osmosdr (serial variant)). */
class Link {
public:
	using RxFn = std::function<void(const uint8_t *, size_t)>;

	virtual ~Link() = default;
	/* Data length, or negative on error. */
	virtual int ctrlOut(uint8_t req, uint16_t value, const void *data, uint16_t len) = 0;
	virtual int ctrlIn(uint8_t req, void *data, uint16_t len) = 0;
	/* Transmit bytes: how many were taken (0 on timeout), or negative on error. */
	virtual int writeSamples(const uint8_t *p, size_t n, long timeoutUs) = 0;
	/* Receive: the stream's bytes go to fn (in order, any split) until stopRx(). */
	virtual void startRx(RxFn fn) = 0;
	virtual void stopRx() = 0;
	virtual std::string serial() const = 0;
	/* Link statistics as sensors (the VRT link's loss counters), and a line for the log. */
	virtual std::vector<std::string> sensorKeys() const { return {}; }
	virtual bool readSensor(const std::string &, std::string &) const { return false; }
	virtual std::string statusLine() const { return ""; }
};

class UsbLink : public Link {
public:
	explicit UsbLink(const std::string &serial)
	{
		if (libusb_init(&ctx_) != 0) {
			throw std::runtime_error("esdr: libusb_init failed");
		}
		if (!openByCriteria(ctx_, serial, usb_)) {
			libusb_exit(ctx_);
			throw std::runtime_error("esdr: device not found" +
						 (serial.empty() ? "" : " (serial " + serial + ")"));
		}
	}

	~UsbLink() override
	{
		stopRx();
		libusb_release_interface(usb_.h, usb_.iface);
		libusb_close(usb_.h);
		libusb_exit(ctx_);
	}

	int ctrlOut(uint8_t req, uint16_t value, const void *data, uint16_t len) override
	{
		return libusb_control_transfer(usb_.h,
					       LIBUSB_ENDPOINT_OUT | LIBUSB_REQUEST_TYPE_VENDOR |
						       LIBUSB_RECIPIENT_DEVICE,
					       req, value, 0, (unsigned char *)data, len, 1000);
	}

	int ctrlIn(uint8_t req, void *data, uint16_t len) override
	{
		return libusb_control_transfer(usb_.h,
					       LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_VENDOR |
						       LIBUSB_RECIPIENT_DEVICE,
					       req, 0, 0, (unsigned char *)data, len, 1000);
	}

	/* Blocking bulk OUT: the device holds the transfer back while its backlog is full. */
	int writeSamples(const uint8_t *p, size_t n, long timeoutUs) override
	{
		int done = 0;
		int r = libusb_bulk_transfer(usb_.h, usb_.ep_out, const_cast<uint8_t *>(p), (int)n,
					     &done, (unsigned int)std::max(1L, timeoutUs / 1000));

		if (r != 0 && r != LIBUSB_ERROR_TIMEOUT) {
			return -1;
		}
		return done;
	}

	void startRx(RxFn fn) override
	{
		fn_ = std::move(fn);
		stop_ = false;
		thread_ = std::thread(&UsbLink::rxLoop, this);
	}

	void stopRx() override
	{
		stop_ = true;
		if (thread_.joinable()) {
			thread_.join();
		}
	}

	std::string serial() const override { return usb_.serial; }

private:
	/*
	 * Async bulk IN into fixed buffers, resubmitted as they complete. No
	 * timeout: queued transfers fill one after another, so a timeout counted
	 * from submission would expire on the later ones at low rates.
	 */
	void rxLoop()
	{
		static constexpr int XFERS = 32;
		static constexpr size_t XFER_BYTES = 16 * ESDR_BLOCK_BYTES;
		std::vector<libusb_transfer *> xfers(XFERS);
		std::vector<std::vector<uint8_t>> bufs(XFERS);

		auto cb = [](libusb_transfer *t) {
			auto *self = reinterpret_cast<UsbLink *>(t->user_data);

			/* A cancelled transfer may still hold data: never drop what arrived. */
			if (t->status == LIBUSB_TRANSFER_COMPLETED ||
			    t->status == LIBUSB_TRANSFER_CANCELLED ||
			    t->status == LIBUSB_TRANSFER_TIMED_OUT) {
				self->fn_(t->buffer, (size_t)t->actual_length);
			}
			if (self->stop_ || libusb_submit_transfer(t) != 0) {
				self->pending_--;
			}
		};
		pending_ = 0;
		for (int k = 0; k < XFERS; k++) {
			bufs[k].resize(XFER_BYTES);
			xfers[k] = libusb_alloc_transfer(0);
			libusb_fill_bulk_transfer(xfers[k], usb_.h, usb_.ep_in, bufs[k].data(),
						  (int)XFER_BYTES, cb, this, 0);
			if (libusb_submit_transfer(xfers[k]) == 0) {
				pending_++;
			}
		}
		while (!stop_) {
			timeval tv{0, 50000};

			libusb_handle_events_timeout(ctx_, &tv);
		}
		for (int k = 0; k < XFERS; k++) {
			libusb_cancel_transfer(xfers[k]);
		}
		/* Until every cancelled transfer has come back (at most a second). */
		for (int tries = 0; tries < 50 && pending_ > 0; tries++) {
			timeval tv{0, 20000};

			libusb_handle_events_timeout(ctx_, &tv);
		}
		for (auto *x : xfers) {
			libusb_free_transfer(x);
		}
	}

	libusb_context *ctx_ = nullptr;
	UsbEsdr usb_;
	RxFn fn_;
	std::thread thread_;
	std::atomic<bool> stop_{true};
	int pending_ = 0;
};

/*
 * The serial transport: request frames and their replies, receive blocks in
 * between (esdr_proto.h). One reader thread sorts what arrives. The port is
 * opened raw without touching DTR/RTS: on USB-Serial-JTAG that resets the chip.
 * A line rate (baud=) matters behind a USB bridge (the MCH2022 badge's RP2040
 * passes it on to the ESP32's UART); USB-Serial-JTAG ignores it.
 */
static speed_t baudSpeed(unsigned long baud)
{
	switch (baud) {
	case 115200: return B115200;
	case 230400: return B230400;
	case 460800: return B460800;
	case 921600: return B921600;
	case 1000000: return B1000000;
	case 1500000: return B1500000;
	case 2000000: return B2000000;
	case 3000000: return B3000000;
	default: throw std::runtime_error("esdr: baud " + std::to_string(baud) + " not supported");
	}
}

class SerialLink : public Link {
public:
	explicit SerialLink(const std::string &port, unsigned long baud = 0) : port_(port)
	{
		fd_ = ::open(port.c_str(), O_RDWR | O_NOCTTY);
		if (fd_ < 0) {
			throw std::runtime_error("esdr: cannot open " + port);
		}
		termios a{};

		tcgetattr(fd_, &a);
		cfmakeraw(&a);
		a.c_cflag |= CLOCAL | CREAD;
		a.c_cflag &= ~HUPCL;
		a.c_cc[VMIN] = 0;
		a.c_cc[VTIME] = 1;
		if (baud != 0) {
			cfsetspeed(&a, baudSpeed(baud));
		}
		tcsetattr(fd_, TCSANOW, &a);
		tcflush(fd_, TCIOFLUSH);
		/*
		 * A previous host may have stopped inside a transmit frame: zeros
		 * complete any payload, then the device resynchronizes on the magic.
		 */
		std::vector<uint8_t> zeros(sizeof(esdr_ser_hdr) + 4096, 0);

		writeAll(zeros.data(), zeros.size(), 0);
		reader_ = std::thread(&SerialLink::readLoop, this);
	}

	~SerialLink() override
	{
		stop_ = true;
		if (reader_.joinable()) {
			reader_.join();
		}
		::close(fd_);
	}

	int ctrlOut(uint8_t req, uint16_t value, const void *data, uint16_t len) override
	{
		std::vector<uint8_t> rep;

		return request(req, 0, value, data, len, rep);
	}

	int ctrlIn(uint8_t req, void *data, uint16_t len) override
	{
		std::vector<uint8_t> rep;
		int r = request(req, ESDR_SER_IN, 0, nullptr, len, rep);

		if (r < 0) {
			return r;
		}
		size_t n = std::min<size_t>(rep.size(), len);

		std::memcpy(data, rep.data(), n);
		return (int)n;
	}

	/* Frames of transmit data; the device's flow control paces the writes. */
	int writeSamples(const uint8_t *p, size_t n, long timeoutUs) override
	{
		size_t done = 0;

		while (done < n) {
			uint16_t k = (uint16_t)std::min<size_t>(n - done, 4096);
			esdr_ser_hdr h{ESDR_SER_MAGIC, ESDR_SER_TX_DATA, 0, 0, k, 0};
			std::lock_guard<std::mutex> g(wm_);

			if (!writeAll(&h, sizeof(h), timeoutUs) || !writeAll(p + done, k, timeoutUs)) {
				return done > 0 ? (int)done : -1;
			}
			done += k;
		}
		return (int)done;
	}

	void startRx(RxFn fn) override
	{
		std::lock_guard<std::mutex> g(rxm_);
		fn_ = std::move(fn);
	}

	void stopRx() override
	{
		std::lock_guard<std::mutex> g(rxm_);
		fn_ = nullptr;
	}

	std::string serial() const override { return port_; }

private:
	bool writeAll(const void *p, size_t n, long timeoutUs)
	{
		const uint8_t *b = static_cast<const uint8_t *>(p);
		int ms = timeoutUs > 0 ? (int)std::max(1L, timeoutUs / 1000) : 2000;

		while (n > 0) {
			pollfd pf{fd_, POLLOUT, 0};

			if (poll(&pf, 1, ms) <= 0) {
				return false;
			}
			ssize_t w = ::write(fd_, b, n);

			if (w < 0) {
				return false;
			}
			b += w;
			n -= (size_t)w;
		}
		return true;
	}

	int request(uint8_t req, uint8_t flags, uint16_t value, const void *data, uint16_t len,
		    std::vector<uint8_t> &rep)
	{
		std::unique_lock<std::mutex> lk(cm_);
		esdr_ser_hdr h{ESDR_SER_MAGIC, req, flags, value, len, 0};

		gotReply_ = false;
		wantReq_ = req;
		{
			std::lock_guard<std::mutex> g(wm_);

			if (!writeAll(&h, sizeof(h), 0) ||
			    ((flags & ESDR_SER_IN) == 0 && len > 0 && !writeAll(data, len, 0))) {
				return -1;
			}
		}
		if (!cv_.wait_for(lk, std::chrono::seconds(3), [&] { return gotReply_; })) {
			SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: no reply to request %u", req);
			return -1;
		}
		if (replyStatus_ != 0) {
			return replyStatus_;
		}
		rep = reply_;
		return (flags & ESDR_SER_IN) != 0 ? (int)rep.size() : (int)len;
	}

	/* Sort the stream into reply frames and receive blocks; skip anything else byte by byte. */
	void readLoop()
	{
		std::vector<uint8_t> buf;
		uint8_t tmp[65536];

		while (!stop_) {
			pollfd pf{fd_, POLLIN, 0};

			if (poll(&pf, 1, 100) <= 0) {
				continue;
			}
			ssize_t r = ::read(fd_, tmp, sizeof(tmp));

			if (r <= 0) {
				continue;
			}
			buf.insert(buf.end(), tmp, tmp + r);
			size_t at = 0;

			while (buf.size() - at >= 4) {
				uint32_t magic;

				std::memcpy(&magic, &buf[at], 4);
				if (magic == ESDR_BLOCK_MAGIC) {
					if (buf.size() - at < ESDR_BLOCK_BYTES) {
						break;
					}
					{
						std::lock_guard<std::mutex> g(rxm_);

						if (fn_) {
							fn_(&buf[at], ESDR_BLOCK_BYTES);
						}
					}
					at += ESDR_BLOCK_BYTES;
				} else if (magic == ESDR_SER_MAGIC) {
					esdr_ser_hdr h;

					if (buf.size() - at < sizeof(h)) {
						break;
					}
					std::memcpy(&h, &buf[at], sizeof(h));
					if (buf.size() - at < sizeof(h) + h.len) {
						break;
					}
					{
						std::lock_guard<std::mutex> g(cm_);

						if (h.req == wantReq_) {
							reply_.assign(&buf[at + sizeof(h)],
								      &buf[at + sizeof(h) + h.len]);
							replyStatus_ = h.status;
							gotReply_ = true;
							cv_.notify_all();
						}
					}
					at += sizeof(h) + h.len;
				} else {
					at++;
				}
			}
			buf.erase(buf.begin(), buf.begin() + (long)at);
		}
	}

	std::string port_;
	int fd_ = -1;
	std::thread reader_;
	std::atomic<bool> stop_{false};
	/* Writes (frames stay whole), requests (one at a time), receive callback. */
	std::mutex wm_, cm_, rxm_;
	std::condition_variable cv_;
	bool gotReply_ = false;
	uint8_t wantReq_ = 0;
	int16_t replyStatus_ = 0;
	std::vector<uint8_t> reply_;
	RxFn fn_;
};

} /* namespace */

/*
 * The framed link (esp_sdr/esdr_link.h) through the MCH2022 badge's RP2040 running
 * apps/mch2022_coproc: its bulk interface 6, blocks through the FPGA where its bitstream allows,
 * else up to 5 Mbaud on the ESP32's UART. One reader thread sorts the frames; blocks come by their
 * length and go on padded to the size the callers expect.
 */
static constexpr uint16_t COPROC_VID = 0x16D0, COPROC_PID = 0x0F9A;
static constexpr uint8_t COPROC_IF_LINK = 6, COPROC_EP_OUT = 0x07, COPROC_EP_IN = 0x87;
/* esp_sdr/mch2022_coproc.h */
static constexpr uint8_t COPROC_REQ_SET_BAUD = 0x10, COPROC_REQ_ESP32_RESET = 0x20,
			 COPROC_REQ_LINK_OPEN = 0x30, COPROC_REQ_LINK_CLOSE = 0x31,
			 COPROC_REQ_FPGA_FASTLINK = 0x40;
static constexpr uint32_t LINK_BOOT_BAUD = 2000000;
/* The FPGA's fast line, in units of 100 kbaud. */
static constexpr uint16_t LINK_FAST_RATE = 150;
/*
 * Wire bytes the device may have on the way: what the RP2040's ring takes if USB stops, on the UART;
 * the FPGA's FIFO and the larger ring behind it, through the FPGA.
 */
static constexpr uint32_t LINK_WINDOW = 16384, LINK_WINDOW_FAST = ESDR_LINK_FPGA_FIFO,
			  LINK_CREDIT_STEP = 4096;

/* A badge with interface 6, of this serial if one is given. */
static bool openCoproc(libusb_context *ctx, const std::string &wantSerial, libusb_device_handle **out,
		       std::string *serial)
{
	libusb_device **list;
	ssize_t n = libusb_get_device_list(ctx, &list);
	bool found = false;

	for (ssize_t i = 0; i < n && !found; i++) {
		libusb_device_descriptor dd;
		libusb_config_descriptor *cfg;
		libusb_device_handle *h;
		char sn[64] = "";

		if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != COPROC_VID ||
		    dd.idProduct != COPROC_PID || libusb_get_active_config_descriptor(list[i], &cfg) != 0) {
			continue;
		}
		bool has_link = cfg->bNumInterfaces > COPROC_IF_LINK;

		libusb_free_config_descriptor(cfg);
		if (!has_link || libusb_open(list[i], &h) != 0) {
			continue;
		}
		if (dd.iSerialNumber != 0) {
			libusb_get_string_descriptor_ascii(h, dd.iSerialNumber, (unsigned char *)sn,
							   sizeof(sn));
		}
		if ((!wantSerial.empty() && wantSerial != sn) ||
		    (out != nullptr && libusb_claim_interface(h, COPROC_IF_LINK) != 0)) {
			libusb_close(h);
			continue;
		}
		if (serial != nullptr) {
			*serial = sn;
		}
		if (out != nullptr) {
			*out = h;
		} else {
			libusb_close(h);
		}
		found = true;
	}
	libusb_free_device_list(list, 1);
	return found;
}

class FramedLink : public Link {
public:
	FramedLink(const std::string &serial, unsigned long baud, bool fast)
	{
		if (libusb_init(&ctx_) != 0) {
			throw std::runtime_error("esdr: libusb_init failed");
		}
		if (!openCoproc(ctx_, serial, &h_, &serial_)) {
			libusb_exit(ctx_);
			throw std::runtime_error("esdr: no MCH2022 badge with interface 6");
		}
		reader_ = std::thread(&FramedLink::readLoop, this);
		decoder_ = std::thread(&FramedLink::decodeLoop, this);
		uint32_t rate = LINK_BOOT_BAUD;

		coproc(COPROC_REQ_SET_BAUD, 0, &rate, sizeof(rate));
		coproc(COPROC_REQ_LINK_OPEN, 0, nullptr, 0);
		if (fast) {
			coproc(COPROC_REQ_FPGA_FASTLINK, LINK_FAST_RATE, nullptr, 0);
		}
		wantFast_ = fast;
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		if (!hello(3)) {
			/* At another rate after a host that went away, or still booting: anew. */
			coproc(COPROC_REQ_ESP32_RESET, 0, nullptr, 0);
			std::this_thread::sleep_for(std::chrono::milliseconds(1500));
			if (!hello(5)) {
				shutdown();
				throw std::runtime_error("esdr: no answer from the ESP32");
			}
		}
		if (fast && !fast_) {
			/* No link bitstream on the FPGA: its pins back to its UART. */
			coproc(COPROC_REQ_FPGA_FASTLINK, 0, nullptr, 0);
		}
		if (fast_) {
			/* The UART only carries requests now. */
			const uint32_t more = LINK_WINDOW_FAST - LINK_WINDOW;

			sendFrame(ESDR_LINK_CREDIT, &more, sizeof(more), nullptr, 0);
		} else if (baud != 0 && baud != LINK_BOOT_BAUD && !setBaud((uint32_t)baud)) {
			SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: staying at %u baud", baud_);
		}
	}

	~FramedLink() override
	{
		if (baud_ != LINK_BOOT_BAUD) {
			setBaud(LINK_BOOT_BAUD);
		}
		sendFrame(ESDR_LINK_BYE, nullptr, 0, nullptr, 0);
		coproc(COPROC_REQ_LINK_CLOSE, 0, nullptr, 0);
		shutdown();
	}

	int ctrlOut(uint8_t req, uint16_t value, const void *data, uint16_t len) override
	{
		std::vector<uint8_t> rep;

		return request(req, 0, value, data, len, rep);
	}

	int ctrlIn(uint8_t req, void *data, uint16_t len) override
	{
		std::vector<uint8_t> rep;
		int r = request(req, ESDR_SER_IN, 0, nullptr, len, rep);

		if (r < 0) {
			return r;
		}
		size_t n = std::min<size_t>(rep.size(), len);

		std::memcpy(data, rep.data(), n);
		return (int)n;
	}

	/* No transmit on the badge's ESP32. */
	int writeSamples(const uint8_t *, size_t, long) override { return -1; }

	void startRx(RxFn fn) override
	{
		std::lock_guard<std::mutex> g(rxm_);
		fn_ = std::move(fn);
	}

	void stopRx() override
	{
		std::lock_guard<std::mutex> g(rxm_);
		fn_ = nullptr;
	}

	std::string serial() const override { return serial_; }

private:
	void shutdown()
	{
		stop_ = true;
		if (reader_.joinable()) {
			reader_.join();
		}
		rxqcv_.notify_all();
		if (decoder_.joinable()) {
			decoder_.join();
		}
		libusb_release_interface(h_, COPROC_IF_LINK);
		libusb_close(h_);
		libusb_exit(ctx_);
	}

	void coproc(uint8_t req, uint16_t value, void *data, uint16_t len)
	{
		libusb_control_transfer(h_, LIBUSB_ENDPOINT_OUT | LIBUSB_REQUEST_TYPE_VENDOR |
					    LIBUSB_RECIPIENT_INTERFACE,
					req, value, COPROC_IF_LINK, (unsigned char *)data, len, 1000);
	}

	bool write(const uint8_t *p, size_t n)
	{
		int done = 0;

		if (libusb_bulk_transfer(h_, COPROC_EP_OUT, const_cast<uint8_t *>(p), (int)n, &done,
					 2000) != 0) {
			return false;
		}
		/* The firmware's buffer completes at a short packet (esp_sdr/mch2022_coproc.h). */
		if (n % 64U == 0U) {
			libusb_bulk_transfer(h_, COPROC_EP_OUT, const_cast<uint8_t *>(p), 0, &done, 2000);
		}
		return true;
	}

	bool sendFrame(uint8_t type, const void *a, size_t alen, const void *b, size_t blen)
	{
		std::vector<uint8_t> wire(ESDR_LINK_ENCODED_MAX(alen + blen) + 1U);
		std::lock_guard<std::mutex> g(wm_);
		size_t n = esdr_link_encode(wire.data(), wire.size(), type, txSeq_++, a, alen, b, blen);

		return n != 0U && write(wire.data(), n);
	}

	bool hello(int tries)
	{
		const esdr_link_hello h{ESDR_LINK_VERSION,
					(uint8_t)(wantFast_ ? ESDR_LINK_HELLO_F_FAST : 0U), 0,
					LINK_WINDOW, 0};
		const uint8_t zero = 0;

		for (int k = 0; k < tries; k++) {
			std::unique_lock<std::mutex> lk(cm_);

			gotHello_ = false;
			unacked_ = 0;
			{
				std::lock_guard<std::mutex> g(wm_);

				/* A zero first ends whatever the device had before this frame. */
				write(&zero, 1);
			}
			sendFrame(ESDR_LINK_HELLO, &h, sizeof(h), nullptr, 0);
			if (cv_.wait_for(lk, std::chrono::milliseconds(300), [&] { return gotHello_; })) {
				return true;
			}
		}
		return false;
	}

	bool setBaud(uint32_t rate)
	{
		std::vector<uint8_t> rep;
		uint32_t r = rate;

		wantFast_ = false;
		if (request(ESDR_REQ_SET_LINK_BAUD, 0, 0, &r, sizeof(r), rep) < 0) {
			return false;
		}
		coproc(COPROC_REQ_SET_BAUD, 0, &r, sizeof(r));
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		if (!hello(3)) {
			return false;
		}
		baud_ = rate;
		return true;
	}

	int request(uint8_t req, uint8_t flags, uint16_t value, const void *data, uint16_t len,
		    std::vector<uint8_t> &rep)
	{
		std::unique_lock<std::mutex> lk(cm_);
		esdr_ser_hdr h{ESDR_SER_MAGIC, req, flags, value, len, 0};

		gotReply_ = false;
		wantReq_ = req;
		if (!sendFrame(ESDR_LINK_REQUEST, &h, sizeof(h), data,
			       (flags & ESDR_SER_IN) == 0 ? len : 0U)) {
			return -1;
		}
		if (!cv_.wait_for(lk, std::chrono::seconds(3), [&] { return gotReply_; })) {
			SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: no reply to request %u", req);
			return -1;
		}
		if (replyStatus_ != 0) {
			return replyStatus_;
		}
		rep = reply_;
		return (flags & ESDR_SER_IN) != 0 ? (int)rep.size() : (int)len;
	}

	void onFrame(uint8_t *wire, size_t n)
	{
		esdr_link_frame f;

		unacked_ += (uint32_t)n + 1U;
		if (unacked_ >= LINK_CREDIT_STEP) {
			uint32_t grant = unacked_;

			unacked_ = 0;
			sendFrame(ESDR_LINK_CREDIT, &grant, sizeof(grant), nullptr, 0);
		}
		if (esdr_link_decode(wire, n, &f) != 0) {
			badFrames_++;
			return;
		}
		if (f.type == ESDR_LINK_BLOCK && f.len >= sizeof(esdr_block_hdr) &&
		    f.len <= ESDR_BLOCK_BYTES) {
			std::memcpy(block_, f.payload, f.len);
			std::memset(block_ + f.len, 0, ESDR_BLOCK_BYTES - f.len);
			std::lock_guard<std::mutex> g(rxm_);

			if (fn_) {
				fn_(block_, ESDR_BLOCK_BYTES);
			}
		} else if (f.type == ESDR_LINK_REPLY && f.len >= sizeof(esdr_ser_hdr)) {
			esdr_ser_hdr h;

			std::memcpy(&h, f.payload, sizeof(h));
			std::lock_guard<std::mutex> g(cm_);

			if (h.req == wantReq_) {
				reply_.assign(f.payload + sizeof(h), f.payload + f.len);
				replyStatus_ = h.status;
				gotReply_ = true;
				cv_.notify_all();
			}
		} else if (f.type == ESDR_LINK_HELLO) {
			std::lock_guard<std::mutex> g(cm_);
			esdr_link_hello h{};

			std::memcpy(&h, f.payload, std::min<size_t>(f.len, sizeof(h)));
			fast_ = (h.flags & ESDR_LINK_HELLO_F_FAST) != 0U;
			gotHello_ = true;
			cv_.notify_all();
		}
	}

	/*
	 * Bulk IN by queued transfers, as UsbLink's: one read at a time leaves USB idle between
	 * them, which at the stream's rate is a tenth of what it carries. What comes goes to
	 * decodeLoop(): the credit it sends is a synchronous write, which a transfer's callback
	 * must not do. The credit also bounds what can wait there.
	 */
	void readLoop()
	{
		static constexpr int XFERS = 4;
		static constexpr size_t XFER_BYTES = 16384;
		std::vector<libusb_transfer *> xfers(XFERS);
		std::vector<std::vector<uint8_t>> bufs(XFERS);

		auto cb = [](libusb_transfer *t) {
			auto *self = reinterpret_cast<FramedLink *>(t->user_data);

			if (t->actual_length > 0) {
				std::lock_guard<std::mutex> g(self->rxqm_);

				self->rxq_.emplace_back(t->buffer, t->buffer + t->actual_length);
				self->rxqcv_.notify_one();
			}
			if (self->stop_ || libusb_submit_transfer(t) != 0) {
				self->pending_--;
			}
		};
		pending_ = 0;
		for (int k = 0; k < XFERS; k++) {
			bufs[k].resize(XFER_BYTES);
			xfers[k] = libusb_alloc_transfer(0);
			libusb_fill_bulk_transfer(xfers[k], h_, COPROC_EP_IN, bufs[k].data(), (int)XFER_BYTES,
						  cb, this, 0);
			if (libusb_submit_transfer(xfers[k]) == 0) {
				pending_++;
			}
		}
		while (!stop_) {
			timeval tv{0, 50000};

			libusb_handle_events_timeout(ctx_, &tv);
		}
		for (int k = 0; k < XFERS; k++) {
			libusb_cancel_transfer(xfers[k]);
		}
		/* Until every cancelled transfer has come back (at most a second). */
		for (int tries = 0; tries < 50 && pending_ > 0; tries++) {
			timeval tv{0, 20000};

			libusb_handle_events_timeout(ctx_, &tv);
		}
		for (auto *x : xfers) {
			libusb_free_transfer(x);
		}
	}

	void decodeLoop()
	{
		std::vector<uint8_t> frame;

		frame.reserve(ESDR_LINK_ENCODED_MAX(ESDR_BLOCK_BYTES));
		for (;;) {
			std::vector<uint8_t> chunk;
			{
				std::unique_lock<std::mutex> g(rxqm_);

				rxqcv_.wait(g, [this] { return stop_ || !rxq_.empty(); });
				if (rxq_.empty()) {
					return;
				}
				chunk = std::move(rxq_.front());
				rxq_.pop_front();
			}
			for (const uint8_t b : chunk) {
				if (b != 0U) {
					frame.push_back(b);
				} else if (!frame.empty()) {
					onFrame(frame.data(), frame.size());
					frame.clear();
				}
			}
		}
	}

	libusb_context *ctx_ = nullptr;
	libusb_device_handle *h_ = nullptr;
	std::string serial_;
	std::thread reader_, decoder_;
	std::atomic<bool> stop_{false};
	int pending_ = 0;
	/* What the transfers brought, for decodeLoop(). */
	std::deque<std::vector<uint8_t>> rxq_;
	std::mutex rxqm_;
	std::condition_variable rxqcv_;
	/* Writes (frames stay whole), requests (one at a time), receive callback. */
	std::mutex wm_, cm_, rxm_;
	std::condition_variable cv_;
	bool gotReply_ = false, gotHello_ = false;
	/* Blocks through the FPGA: asked for, and what the device's hello said. */
	bool wantFast_ = false, fast_ = false;
	uint8_t wantReq_ = 0;
	int16_t replyStatus_ = 0;
	std::vector<uint8_t> reply_;
	RxFn fn_;
	uint16_t txSeq_ = 0;
	uint32_t baud_ = LINK_BOOT_BAUD;
	uint32_t unacked_ = 0;
	uint64_t badFrames_ = 0;
	uint8_t block_[ESDR_BLOCK_BYTES];
};

/*
 * Transmit over the VRT link: the board runs apps/vrt_49_2, the half duplex image, or the older transmit-only one (doc/dev/txs.md "Network protocol").
 *
 * The session, credit and pacing logic is tools/tx_core.h, the same as vrt_tx (the command line sender)
 * uses; this class is its threads and sockets. The VrtLink's receive thread owns the socket and passes
 * every datagram here while a transmit stream is active (onDatagram: TXAK, TXST, TXPO, VRTC, VRTK, VRTB).
 *
 *  - writeStream() converts the application's samples to the wire format (iq8, or ready DAC words with
 *    tx_fmt=w32), saturates them to +-tx_max_amp (the board does not clip) and pushes them into a ring
 *    (tx_ring_ms, 50 ms by default): it blocks while the ring is full, up to the timeout.
 *  - The sender thread is vrt_tx's: it plans with the core (credit limited bursts of at most TX_BURST
 *    packets, line rate capped at tx_max_mbps), takes the packets from the ring and sends them with
 *    sendmmsg from the same socket as the control messages (the board's hook accepts the subscriber's
 *    address and port), then sleeps to the plan's wake time, the last tx_spin_us of it spinning. It does
 *    not start before the ring holds a quarter of itself (or 60 ms have passed), so that the lead the
 *    credit allows is there. When the application is late the ring runs dry: the sender waits while the
 *    board still has more than half a window ahead, then sends zero packets (an UNDERFLOW event).
 *  - The control thread sends what the core's txc_poll() asks (subscription renewals, pings, TXGO, TXEN).
 *  - END_BURST drains the ring and sends TXEN; the board answers ENDED and the session is over (VRTX).
 *    The next write starts a new session (a new handshake: a second or so, and with RF the board must be
 *    armed again with `tx arm`).
 */
enum class TxIn { I8, I16, F32 };

struct TxConfig {
	bool rf = false, allowAmp = false, w32 = false, rt = false;
	int maxAmp = 4;
	double armWaitS = 60.0, ringMs = 50.0;
	uint32_t maxMbps = TXP_MAX_MBPS;
	int spinUs = 30;
	uint16_t dport = 4994;
};

class VrtTx {
public:
	VrtTx(int fd, const sockaddr_storage &peer, socklen_t peerLen, const std::string &label)
		: fd_(fd), label_(label)
	{
		std::memcpy(&data_, &peer, peerLen);
		dataLen_ = peerLen;
		/* never reallocated: a write converting outside the lock and the sender use them while a stop runs */
		conv_.assign(CHUNK * 4, 0);
		pkts_.assign((size_t)MAX_BATCH * PKT_MAX, 0);
	}

	~VrtTx() { stop(); }

	void configure(const TxConfig &c)
	{
		cfg_ = c;
		if (data_.ss_family == AF_INET) {
			reinterpret_cast<sockaddr_in *>(&data_)->sin_port = htons(c.dport);
		} else {
			reinterpret_cast<sockaddr_in6 *>(&data_)->sin6_port = htons(c.dport);
		}
	}

	const TxConfig &config() const { return cfg_; }
	/* threads exist: an activation is under way or the stream runs (until stop() has joined them) */
	bool active() const { return active_; }
	/* the run is up (start() returned 0) and stop() has not begun to end it */
	bool running() const { return running_; }
	/*
	 * Half duplex image: the receive stream of the same device holds the subscription too. A run that ends then
	 * does not send VRTX (it would end the receive stream as well): the board goes back to receiving by itself,
	 * the receive stream's renewals keep the subscription.
	 */
	void setKeepSub(bool keep)
	{
		std::lock_guard<std::mutex> g(m_);

		keepSub_ = keep;
		if (!keep && vrtxOwed_) {
			/* the session ended while the receive stream held the subscription, and it has let go: the VRTX is due now */
			vrtxOwed_ = false;
			sendVrtxNow();
		}
	}
	/*
	 * Half duplex image: what the receive stream of the same device needs of the sessions (atomics only, set with m_ held
	 * and read by the receive thread): live while a session is under way (it starts and until the board has said
	 * ended, or failed), gate closed by each new session, quiet since when the last one ended.
	 */
	void attachGate(std::atomic<bool> *live, std::atomic<bool> *gate, std::atomic<int64_t> *quietNs)
	{
		gLive_ = live;
		gGate_ = gate;
		gQuiet_ = quietNs;
	}
	bool forwarding() const { return fwd_; }

	/*
	 * An activation that is under way when deactivateStream() comes (another thread) must not be overtaken: the caller
	 * clears the request before it starts one and raises it when it deactivates while one is under way. start() looks at
	 * it where it makes the stream active, under lifeM_, so that a request is either seen there or finds the stream
	 * active (and stop() ends the wait).
	 */
	void clearAbort()
	{
		std::lock_guard<std::mutex> lg(lifeM_);

		abortReq_ = false;
	}

	void requestAbort()
	{
		std::lock_guard<std::mutex> lg(lifeM_);

		abortReq_ = true;
	}

	/* Subscribes, sends TXGO and waits for the run (or the refusal). 0, or a negative errno with err. */
	int start(uint32_t rateMsps, TxIn in, std::string &err)
	{
		std::unique_lock<std::mutex> lg(lifeM_); /* from the first check to the threads: no stop() runs in between */

		if (abortReq_) {
			abortReq_ = false;
			err = "esdr: tx: stopped while starting";
			return -ECANCELED;
		}
		if (active_) {
			err = "esdr: the transmit stream is already active";
			return -EBUSY;
		}
		if (rateMsps != 20 && rateMsps != 40) {
			err = "esdr: the transmit stream runs at 20 or 40 MS/s only";
			return -EINVAL;
		}
		in_ = in;
		rate_ = rateMsps;
		fmt_ = cfg_.w32 ? TXP_FMT_WORD32 : TXP_FMT_IQ8;
		sb_ = cfg_.w32 ? 4U : 2U;
		{
			/* the stream must fit the line cap: packets a second times wire bits (as vrt_tx) */
			uint32_t pw = 1404U / sb_;
			double mbps = (double)rate_ * 1e6 / (double)pw *
				      (double)(TXC_HDR_BYTES + pw * sb_ + TXP_WIRE_OVERHEAD) * 8.0 / 1e6;

			if (mbps > (double)cfg_.maxMbps) {
				char b[200];

				snprintf(b, sizeof(b),
					 "esdr: %u MS/s %s needs %.0f Mb/s on the wire, over tx_max_mbps %u: it cannot "
					 "be sent (the loopback has no wire: raise tx_max_mbps there)",
					 rate_, cfg_.w32 ? "w32" : "iq8", mbps, cfg_.maxMbps);
				err = b;
				return -EINVAL;
			}
		}
		lim_ = cfg_.w32 ? (cfg_.allowAmp ? 511 : 4 * cfg_.maxAmp) : (cfg_.allowAmp ? 127 : cfg_.maxAmp);
		{
			std::lock_guard<std::mutex> g(m_);
			size_t samples = std::max<size_t>(65536, (size_t)((double)rate_ * 1000.0 * cfg_.ringMs));

			ring_.assign(samples * sb_, 0);
			head_ = tail_ = 0;
			wrote_ = sentPk_ = sentWords_ = sendErr_ = starvedPk_ = 0;
			underSelf_ = 0;
			uBase_ = lostBase_ = lateBase_ = resyncBase_ = repU_ = repT_ = 0;
			clipped_ = 0;
			clipLogged_ = failLogged_ = false;
			burstReq_ = endPending_ = false;
			burstAcks_ = 0;
			pwait_ = 0;
			restart_ = false;
			quit_ = false;
			std::memset(&core_, 0, sizeof(core_));
			newSession();
		}
		int sb = 1 << 20;

		(void)setsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &sb, sizeof(sb));
		/* a stop() from another thread (a deactivation while this waits) joins only what exists */
		active_ = true;
		fwd_ = true;
		ctl_ = std::thread(&VrtTx::ctlLoop, this);
		snd_ = std::thread(&VrtTx::sendLoop, this);
		lg.unlock();

		std::unique_lock<std::mutex> lk(m_);
		auto deadline = Clock::now() + std::chrono::milliseconds((int64_t)(cfg_.armWaitS * 1000.0) + 15000);
		bool got = ecv_.wait_until(lk, deadline, [&] {
			return quit_ || core_.state == TXC_RUN || core_.state == TXC_FAILED || core_.state == TXC_DONE;
		});

		if (!got || quit_ || core_.state != TXC_RUN) {
			const bool busy = got && !quit_ && failIsBusy();

			err = quit_ ? "esdr: tx: stopped while starting" : failText(got);
			/* no run, nothing queued: no drain to wait for */
			quit_ = true;
			lk.unlock();
			stop();
			return busy ? -EBUSY : -EIO;
		}
		lk.unlock();
		/*
		 * The run is up. It counts as running only if no stop() has started meanwhile: stop() sets quit_ first and then
		 * takes lifeM_ to end the threads, which clears running_, so that a deactivation cannot be overtaken by this.
		 */
		lg.lock();
		if (!quit_) {
			running_ = true;
			return 0;
		}
		lg.unlock();
		err = "esdr: tx: stopped while starting";
		stop();
		return -EIO;
	}

	/*
	 * Deactivate: drains what the ring holds (bounded), ends the run, joins the threads. A start that is still
	 * waiting for its run (state before TXC_RUN, nothing queued) is abandoned at once: there is nothing to drain.
	 * Callable from any thread, also twice (the second call returns when the first has finished).
	 */
	void stop()
	{
		if (!active_) {
			return;
		}
		{
			std::unique_lock<std::mutex> lk(m_);
			const bool queued = head_ != tail_;
			const bool running = core_.state == TXC_RUN || core_.state == TXC_END;

			/*
			 * What was written is played: a run is drained, and so is a burst queued for a session that has not
			 * started (after END_BURST: a restart, or one still in its handshake or waiting for the arming).
			 */
			if (core_.state != TXC_FAILED && (running || queued) && !quit_) {
				if (sessionOver_ && !restart_) {
					restart_ = true;
					ccv_.notify_one();
				}
				endPending_ = true;
				scv_.notify_all();
				auto deadline = Clock::now() + std::chrono::milliseconds(
					(int64_t)cfg_.ringMs + 6000 + (cfg_.rf ? (int64_t)(cfg_.armWaitS * 1000.0) : 0));

				if (!ecv_.wait_until(lk, deadline, [&] { return (sessionOver_ && !restart_) || quit_; })) {
					SoapySDR_logf(SOAPY_SDR_WARNING,
						      "esdr: tx: the board did not report the end of the run in time");
				}
			}
			if (head_ != tail_) {
				SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: tx: %llu samples were queued and not played (the run %s)",
					      (unsigned long long)((head_ - tail_) / sb_),
					      core_.state == TXC_FAILED ? "failed" : "ended before them");
			}
			quit_ = true;
		}
		scv_.notify_all();
		pcv_.notify_all();
		ccv_.notify_all();
		ecv_.notify_all();
		std::lock_guard<std::mutex> lg(lifeM_); /* one caller joins, the others wait for it */

		if (!active_) {
			return;
		}
		if (snd_.joinable()) {
			snd_.join();
		}
		if (ctl_.joinable()) {
			ctl_.join();
		}
		std::lock_guard<std::mutex> g(m_);

		if (!vrtxSent_ && core_.have_cookie) {
			sendVrtx();
		}
		if (vrtxOwed_ && !keepSub_) {
			vrtxOwed_ = false;
			sendVrtxNow();
		}
		fwd_ = false;
		running_ = false;
		active_ = false;
		SoapySDR_logf(SOAPY_SDR_INFO,
			      "esdr: tx stopped: %llu samples written, %llu packets sent, board underruns %u, lost "
			      "%llu, late %llu words, resyncs %llu, starved %llu packets, clipped %llu samples, "
			      "send errors %llu",
			      (unsigned long long)wrote_, (unsigned long long)sentPk_, counts().underruns,
			      (unsigned long long)counts().lost, (unsigned long long)counts().late,
			      (unsigned long long)counts().resyncs, (unsigned long long)starvedPk_,
			      (unsigned long long)clipped_, (unsigned long long)sendErr_);
	}

	/* writeStream: samples in the application's format; flags in: END_BURST. */
	int write(const void *in, size_t n, int &flags, long timeoutUs)
	{
		const bool endBurst = (flags & SOAPY_SDR_END_BURST) != 0;
		const auto deadline = Clock::now() + std::chrono::microseconds(timeoutUs);
		const size_t inBytes = in_ == TxIn::I8 ? 2 : in_ == TxIn::I16 ? 4 : 8;
		const uint8_t *src = static_cast<const uint8_t *>(in);
		size_t done = 0;

		flags = 0;
		if (!active_) {
			return SOAPY_SDR_STREAM_ERROR;
		}
		std::unique_lock<std::mutex> lk(m_);

		if (core_.state == TXC_FAILED) {
			return failedWrite();
		}
		if (n != 0 && (endPending_ || sessionOver_)) {
			/*
			 * A new burst after END_BURST: wait for the old session to end, then for the new one to be set up
			 * (newSession() runs on the control thread; the burst's samples and its END_BURST belong to it).
			 */
			if (!pcv_.wait_until(lk, deadline, [&] { return sessionOver_ || quit_; })) {
				return SOAPY_SDR_TIMEOUT;
			}
			if (quit_) {
				return SOAPY_SDR_STREAM_ERROR;
			}
			if (core_.state == TXC_FAILED) {
				return failedWrite();
			}
			if (!restart_) {
				restart_ = true;
				ccv_.notify_one();
			}
			if (!pcv_.wait_until(lk, deadline, [&] { return !sessionOver_ || quit_; })) {
				return SOAPY_SDR_TIMEOUT;
			}
			if (quit_) {
				return SOAPY_SDR_STREAM_ERROR;
			}
		}
		while (done < n) {
			size_t want = std::min<size_t>(n - done, 2048);

			pwait_ = want;
			bool ok = pcv_.wait_until(lk, deadline, [&] {
				return freeSamples() >= want || quit_ || core_.state == TXC_FAILED;
			});

			pwait_ = 0;
			if (!ok) {
				break;
			}
			if (quit_) {
				return SOAPY_SDR_STREAM_ERROR;
			}
			if (core_.state == TXC_FAILED) {
				return failedWrite();
			}
			size_t k = std::min({n - done, freeSamples(), CHUNK});

			lk.unlock();
			uint64_t clip = convert(src + done * inBytes, k, conv_.data());
			lk.lock();
			if (quit_) {
				return SOAPY_SDR_STREAM_ERROR; /* stopped meanwhile: the ring is not written to */
			}
			if (clip != 0) {
				clipped_ += clip;
				if (!clipLogged_) {
					clipLogged_ = true;
					SoapySDR_logf(SOAPY_SDR_WARNING,
						      "esdr: tx: samples above %d %s counts are clipped (tx_max_amp %d%s): "
						      "the board does not clip; counted in sensor vrt_tx_clipped",
						      lim_, cfg_.w32 ? "DAC" : "iq8", cfg_.maxAmp,
						      cfg_.allowAmp ? ", tx_allow_amp: full scale" : "");
				}
			}
			push(conv_.data(), k * sb_);
			wrote_ += k;
			done += k;
			lk.unlock();
			scv_.notify_one();
			lk.lock();
		}
		if (done == n && endBurst && !sessionOver_) {
			/* the mark belongs to this session: newSession() leaves it alone, the end of the session clears it */
			endPending_ = true;
			burstReq_ = true;
			scv_.notify_all();
		}
		if (done == 0 && n != 0) {
			return SOAPY_SDR_TIMEOUT;
		}
		return (int)done;
	}

	/*
	 * readStreamStatus: UNDERFLOW (the application's samples ran out, or the board played a window
	 * without data), TIME_ERROR (late or lost words, a resync), 0 with END_BURST when the board says
	 * the drained burst ended, else TIMEOUT. Events of an earlier session are kept until read.
	 */
	int readStatus(int &flags, long timeoutUs)
	{
		const auto deadline = Clock::now() + std::chrono::microseconds(timeoutUs);
		std::unique_lock<std::mutex> lk(m_);
		int ret = 0;

		flags = 0;
		auto pending = [&] {
			if (burstAcks_ != 0) {
				burstAcks_--;
				flags = SOAPY_SDR_END_BURST;
				ret = 0;
				return true;
			}
			if (underTotal() != repU_) {
				repU_ = underTotal();
				ret = SOAPY_SDR_UNDERFLOW;
				return true;
			}
			if (timeTotal() != repT_) {
				repT_ = timeTotal();
				ret = SOAPY_SDR_TIME_ERROR;
				return true;
			}
			return false;
		};

		if (!ecv_.wait_until(lk, deadline, pending)) {
			return SOAPY_SDR_TIMEOUT;
		}
		return ret;
	}

	/* The receive thread: a datagram from the board's control port. */
	void onDatagram(int64_t now, const uint8_t *b, size_t len)
	{
		bool wakeSend = false, wakeEv = false, wakeAll = false;
		{
			std::lock_guard<std::mutex> g(m_);

			if (!active_) {
				return;
			}
			enum txc_state before = core_.state;
			unsigned ev = txc_rx(&core_, now, b, len);

			if ((ev & TXC_EV_ARMWAIT) != 0U && !armLogged_) {
				armLogged_ = true;
				SoapySDR_logf(SOAPY_SDR_WARNING,
					      "esdr: tx: RF refused: waiting for `tx arm <minutes>` on the board's UART "
					      "(subscriber %s), asking again every second for up to %.0f s",
					      localAddr().c_str(), cfg_.armWaitS);
			}
			if ((ev & TXC_EV_STATUS) != 0U) {
				wakeSend = true;
				if (underTotal() != repU_ || timeTotal() != repT_) {
					wakeEv = true;
				}
			}
			if ((ev & ~TXC_EV_STATUS) != 0U) {
				wakeEv = true;
			}
			if (core_.state != before) {
				wakeAll = true;
			}
		}
		/* wake the others with the lock free: they would only run into it */
		if (wakeAll) {
			ecv_.notify_all();
			ccv_.notify_one();
			scv_.notify_all();
			pcv_.notify_all();
		} else {
			if (wakeSend) {
				scv_.notify_one();
			}
			if (wakeEv) {
				ecv_.notify_all();
			}
		}
	}

	bool sensor(const std::string &key, uint64_t &v) const
	{
		std::lock_guard<std::mutex> g(m_);

		if (key == "vrt_tx_packets") {
			v = sentPk_;
		} else if (key == "vrt_tx_underruns") {
			v = underTotal();
		} else if (key == "vrt_tx_lost_words") {
			v = lostBase_ + counts().lost;
		} else if (key == "vrt_tx_late_words") {
			v = lateBase_ + counts().late;
		} else if (key == "vrt_tx_resyncs") {
			v = resyncBase_ + counts().resyncs;
		} else if (key == "vrt_tx_clipped") {
			v = clipped_;
		} else {
			return false;
		}
		return true;
	}

	static std::vector<std::string> sensorKeys()
	{
		return {"vrt_tx_packets", "vrt_tx_underruns", "vrt_tx_lost_words",
			"vrt_tx_late_words", "vrt_tx_resyncs", "vrt_tx_clipped"};
	}

private:
	using Clock = std::chrono::steady_clock;
	static constexpr size_t CHUNK = 4096;
	static constexpr uint32_t MAX_BATCH = 16;
	static constexpr size_t PKT_MAX = 1500;

	static int64_t nowNs()
	{
		return std::chrono::duration_cast<std::chrono::nanoseconds>(
			       Clock::now().time_since_epoch()).count();
	}

	static Clock::time_point at(int64_t ns) { return Clock::time_point(std::chrono::nanoseconds(ns)); }

	/* m_ held. */
	struct txc_counts counts() const { return txc_counts(&core_); }
	/* Events since the stream started, over all its sessions (m_ held). */
	uint64_t underTotal() const { return underSelf_ + uBase_ + counts().underruns; }
	uint64_t timeTotal() const
	{
		struct txc_counts k = counts();

		return lostBase_ + lateBase_ + resyncBase_ + k.lost + k.late + k.resyncs;
	}

	/*
	 * A new session (m_ held): the core and its counts from the start; what the last one counted goes into
	 * the bases, so that an event not yet read, and the end-of-burst ack, survive. The END_BURST mark
	 * (endPending_) is not touched: it belongs to the burst written after this call.
	 */
	void newSession()
	{
		struct txc_counts k = counts();

		uBase_ += k.underruns;
		lostBase_ += k.lost;
		lateBase_ += k.late;
		resyncBase_ += k.resyncs;
		txc_init(&core_, rate_, fmt_, cfg_.rf ? TXP_GO_RF : 0U, 0U, (uint32_t)rng_(), 0U, cfg_.maxMbps);
		core_.arm_wait_ns = (int64_t)(cfg_.armWaitS * 1e9);
		started_ = stopSent_ = vrtxSent_ = sessionOver_ = armLogged_ = starving_ = false;
		vrtxOwed_ = false; /* this session's handshake renews the subscription */
		restart_ = false;
		tRun_ = 0;
		lastSt_ = TXC_HELLO;
		if (gLive_ != nullptr) {
			*gLive_ = true;
			*gGate_ = true; /* the receive stream pauses again for this session */
		}
		pcv_.notify_all();
	}

	size_t freeSamples() const { return (ring_.size() - (size_t)(head_ - tail_)) / sb_; }

	void push(const uint8_t *p, size_t bytes)
	{
		for (size_t done = 0; done < bytes;) {
			size_t at = (size_t)(head_ % ring_.size());
			size_t k = std::min(bytes - done, ring_.size() - at);

			std::memcpy(&ring_[at], p + done, k);
			head_ += k;
			done += k;
		}
	}

	/* Copies bytes out of the ring (they are there). */
	void pop(uint8_t *o, size_t bytes)
	{
		for (size_t done = 0; done < bytes;) {
			size_t at = (size_t)(tail_ % ring_.size());
			size_t k = std::min(bytes - done, ring_.size() - at);

			std::memcpy(o + done, &ring_[at], k);
			tail_ += k;
			done += k;
		}
	}

	std::string localAddr() const
	{
		sockaddr_storage la{};
		socklen_t ll = sizeof(la);
		char s[INET6_ADDRSTRLEN] = "?";

		if (getsockname(fd_, reinterpret_cast<sockaddr *>(&la), &ll) == 0) {
			if (la.ss_family == AF_INET6) {
				inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6 *>(&la)->sin6_addr, s, sizeof(s));
			} else {
				inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(&la)->sin_addr, s, sizeof(s));
			}
		}
		return s;
	}

	/* The text of a refused or failed start or run (m_ held). */
	std::string failText(bool got) const
	{
		char b[400];

		if (!got) {
			return "esdr: tx: no run within the time allowed";
		}
		switch (core_.fail) {
		case TXC_FAIL_NOCONT:
			if (core_.t_go != 0) {
				snprintf(b, sizeof(b),
					 "esdr: tx: %s answers the subscription but not TXGO: it does not run "
					 "the transmit side of apps/vrt_49_2 (a receive-only board does not know TXGO)", label_.c_str());
			} else {
				snprintf(b, sizeof(b), "esdr: tx: no answer from %s to the subscription (the transmit "
					 "image listens on UDP port 4992)", label_.c_str());
			}
			return b;
		case TXC_FAIL_BUSY:
			return "esdr: tx: busy: another application has the board (VRTB, or TXAK busy); a board "
			       "serves one host at a time, receiving or transmitting";
		case TXC_FAIL_REFUSED:
			switch (core_.ak.code) {
			case TXP_RF_REFUSED:
				snprintf(b, sizeof(b),
					 "esdr: tx: the board refused RF (code 5): not armed within %.0f s (type `tx arm "
					 "<minutes>` on the board's UART, subscriber %s), or the carrier is out of band; "
					 "set tx_arm_wait to wait longer", cfg_.armWaitS, localAddr().c_str());
				return b;
			case 2:
				return "esdr: tx: the board refused the sample rate (code 2)";
			case 3:
				return "esdr: tx: the board refused the format (code 3)";
			case 4:
				return "esdr: tx: the board refused the flags (code 4)";
			case 6:
				return "esdr: tx: busy: another application has the board (TXAK code 6: this host is "
				       "not its subscriber); a board serves one host at a time, receiving or transmitting";
			case 7:
				return "esdr: tx: the board has no resource for the run (code 7)";
			case TXP_UNSUPPORTED:
				return "esdr: tx: this image does not transmit (TXAK code 8: a one core or injector "
				       "build of apps/vrt_49_2)";
			default:
				snprintf(b, sizeof(b), "esdr: tx: the board refused TXGO (code %u)", core_.ak.code);
				return b;
			}
		case TXC_FAIL_BADACK:
			snprintf(b, sizeof(b), "esdr: tx: the board's TXAK allows %u words a packet: no whole packet fits",
				 core_.ak.max_words);
			return b;
		case TXC_FAIL_ENDED:
			return "esdr: tx: the board ended the run (status ended or not running for 200 ms, or silent "
			       "for 2 s; a run lasts 3600 s at most)";
		default:
			return "esdr: tx: the run did not start";
		}
	}

	/* The start failed because another host has the board (m_ held): VRTB, TXAK busy or "not the subscriber". */
	bool failIsBusy() const
	{
		return core_.fail == TXC_FAIL_BUSY || (core_.fail == TXC_FAIL_REFUSED && core_.ak.code == 6);
	}

	int failedWrite()
	{
		if (!failLogged_) {
			failLogged_ = true;
			SoapySDR_logf(SOAPY_SDR_ERROR, "%s", failText(true).c_str());
		}
		return SOAPY_SDR_STREAM_ERROR;
	}

	bool sendCtl(const uint8_t *d, size_t n)
	{
		if (::send(fd_, d, n, 0) < 0 && errno != EAGAIN && errno != ECONNREFUSED) {
			SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: tx: cannot send to %s: %s", label_.c_str(),
				      strerror(errno));
			return false;
		}
		return true;
	}

	/* m_ held: VRTX + cookie, if the session got a cookie. */
	void sendVrtxNow()
	{
		uint8_t m[12];
		int len;

		txc_vrts(&core_, m, &len);
		std::memcpy(m, "VRTX", 4);
		if (core_.have_cookie) {
			sendCtl(m, 12);
		}
	}

	/*
	 * m_ held: the session's end. Not sent while the receive stream of the same device uses the subscription (half
	 * duplex image): it is owed, and goes out when the receive stream lets go (setKeepSub(false)) or at stop().
	 */
	void sendVrtx()
	{
		vrtxSent_ = true;
		if (!core_.have_cookie) {
			return;
		}
		if (keepSub_) {
			vrtxOwed_ = true;
			return;
		}
		sendVrtxNow();
	}

	void ctlLoop()
	{
		std::unique_lock<std::mutex> lk(m_);
		/* what txc_poll() wants sent: queued under the lock, sent outside it (a send is a system call that may
		 * take the thread off the CPU, and the sender and the writer wait for this lock) */
		uint8_t q[8][64];
		size_t ql[8];

		while (!quit_) {
			int64_t now = nowNs();
			int n;

			if (restart_) {
				newSession();
				ecv_.notify_all();
			}
			enum txc_state st = core_.state;

			if (st != lastSt_) {
				lastSt_ = st;
				ecv_.notify_all();
				scv_.notify_all();
			}
			if (st == TXC_DONE || st == TXC_FAILED) {
				if (!vrtxSent_) {
					sendVrtx();
					if (gLive_ != nullptr) {
						/* the board is going back to receiving (or is gone): the receive stream's silence counts from here, and
						 * its gate opens at the first packet */
						*gQuiet_ = nowNs();
						*gLive_ = false;
					}
					sessionOver_ = true;
					endPending_ = false; /* the burst, or the stop's drain, is over with its session */
					if (burstReq_) {
						/* one ack for each burst the board ended, kept until read (a session that failed has none) */
						burstAcks_ += st == TXC_DONE ? 1U : 0U;
						burstReq_ = false;
					}
					ecv_.notify_all();
					pcv_.notify_all();
				}
				ccv_.wait_for(lk, std::chrono::milliseconds(50));
				continue;
			}
			unsigned nq = 0;

			while (nq < 8U && (n = txc_poll(&core_, now, q[nq], sizeof(q[nq]))) > 0) {
				ql[nq++] = (size_t)n;
			}
			if (nq != 0U) {
				lk.unlock();
				for (unsigned k = 0; k < nq; k++) {
					sendCtl(q[k], ql[k]);
				}
				lk.lock();
				if (quit_) {
					break;
				}
			}
			if (core_.state != lastSt_ || restart_) {
				continue;
			}
			int64_t wake = std::min<int64_t>(txc_wake(&core_), now + 5000000LL);

			ccv_.wait_until(lk, at(wake));
		}
	}

	void sendLoop()
	{
		/* a wake from clock_nanosleep may be up to the timer slack (50 us by default) late: the packets are paced to 10s of us */
		(void)prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
		if (cfg_.rt) {
			/* as vrt_tx --rt: SCHED_FIFO 20 for the sender (needs the privilege; else plain scheduling) */
			sched_param sp{};

			sp.sched_priority = 20;
			int r = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

			if (r != 0) {
				SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: tx_rt: SCHED_FIFO refused (%s), plain scheduling",
					      strerror(r));
			}
		}
		std::unique_lock<std::mutex> lk(m_);

		while (!quit_) {
			if (core_.state != TXC_RUN || sessionOver_) {
				tRun_ = 0;
				started_ = false;
				scv_.wait_for(lk, std::chrono::milliseconds(5));
				continue;
			}
			const int64_t now = nowNs();
			const size_t pktBytes = (size_t)core_.pkt_words * sb_;
			size_t have = (size_t)(head_ - tail_);

			if (tRun_ == 0) {
				tRun_ = now;
			}
			if (!started_) {
				if (have >= ring_.size() / 4 || endPending_ || now - tRun_ > 60000000LL) {
					started_ = true;
				} else {
					scv_.wait_for(lk, std::chrono::milliseconds(2));
					continue;
				}
			}
			size_t whole = have / pktBytes;
			bool tail = false, zeros = false;
			uint32_t maxpk = (uint32_t)std::min<size_t>(whole, MAX_BATCH);

			if (whole == 0 && have != 0 && endPending_) {
				tail = true; /* the last, partial packet of the burst: padded with zeros */
				maxpk = 1;
			} else if (whole == 0) {
				if (endPending_) {
					/* all sent: drain */
					if (!stopSent_) {
						stopSent_ = true;
						txc_stop(&core_);
						ccv_.notify_one();
					}
					scv_.wait_for(lk, std::chrono::milliseconds(5));
					continue;
				}
				int64_t lead = (int64_t)core_.pace.sent - (int64_t)txp_pace_play(&core_.pace, now);

				if (lead < (int64_t)core_.pace.group / 2) {
					zeros = true; /* the application is late and the board runs dry: play zeros */
					maxpk = 2;
				} else {
					scv_.wait_for(lk, std::chrono::milliseconds(1));
					continue;
				}
			}
			struct txp_plan pl;
			uint32_t np = txc_plan(&core_, now, maxpk, &pl);

			if (np == 0) {
				if (pl.credit_bound) {
					scv_.wait_for(lk, std::chrono::milliseconds(1));
				} else {
					lk.unlock();
					sleepUntil(pl.wake_ns, 0);
					lk.lock();
				}
				continue;
			}
			if (zeros) {
				if (!starving_) {
					starving_ = true;
					underSelf_++;
					ecv_.notify_all();
				}
				starvedPk_ += np;
			} else {
				starving_ = false;
			}
			const uint32_t len = txc_packet_bytes(&core_);

			for (uint32_t k = 0; k < np; k++) {
				uint8_t *p = &pkts_[(size_t)k * PKT_MAX];

				txc_header(&core_, p, pl.first + (uint64_t)k * core_.pkt_words);
				if (zeros) {
					std::memset(p + TXC_HDR_BYTES, 0, pktBytes);
				} else if (tail) {
					size_t h = (size_t)(head_ - tail_);

					pop(p + TXC_HDR_BYTES, h);
					std::memset(p + TXC_HDR_BYTES + h, 0, pktBytes - h);
				} else {
					pop(p + TXC_HDR_BYTES, pktBytes);
				}
			}
			const bool wakeWriter = pwait_ != 0 && freeSamples() >= pwait_;

			lk.unlock();
			if (wakeWriter) {
				pcv_.notify_one();
			}
			const uint32_t sent = sendBatch(np, len); /* those the kernel took (a send error leaves the rest) */

			sentPk_ += sent;
			sentWords_ += (uint64_t)sent * (len - TXC_HDR_BYTES) / sb_;
			sleepUntil(pl.wake_ns, cfg_.spinUs * 1000LL);
			lk.lock();
		}
	}

	void sleepUntil(int64_t w, int64_t spinNs)
	{
		if (w - spinNs > nowNs() + 5000) {
			int64_t t = w - spinNs;
			timespec ts{(time_t)(t / 1000000000LL), (long)(t % 1000000000LL)};

			clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
		}
		while (spinNs > 0 && nowNs() < w && !quit_) {
			/* spin the last stretch */
		}
	}

	/* The sender thread only (pkts_ is its). Returns how many of the n packets were sent. */
	uint32_t sendBatch(uint32_t n, uint32_t len)
	{
		iovec iov[MAX_BATCH];
		mmsghdr mm[MAX_BATCH];
		uint32_t done = 0;

		for (uint32_t k = 0; k < n; k++) {
			iov[k] = {&pkts_[(size_t)k * PKT_MAX], len};
			std::memset(&mm[k], 0, sizeof(mm[k]));
			mm[k].msg_hdr.msg_name = &data_;
			mm[k].msg_hdr.msg_namelen = dataLen_;
			mm[k].msg_hdr.msg_iov = &iov[k];
			mm[k].msg_hdr.msg_iovlen = 1;
		}
		while (done < n && !quit_) {
			int r = sendmmsg(fd_, mm + done, n - done, 0);

			if (r < 0) {
				if (errno == EINTR) {
					continue;
				}
				if (errno == EAGAIN || errno == ENOBUFS) {
					timespec ts{0, 20000};

					nanosleep(&ts, nullptr);
					continue;
				}
				if (sendErr_++ == 0) {
					SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: tx: cannot send data to %s: %s",
						      label_.c_str(), strerror(errno));
				}
				break;
			}
			done += (uint32_t)r;
		}
		return done;
	}

	/*
	 * The application's samples as wire samples, saturated to +-lim_: returns how many samples had
	 * a component clipped. iq8: I,Q bytes in iq8 counts; w32: the DAC word of I and Q (10 bit fields,
	 * bits 9:0 and 19:10, 4 DAC counts per iq8 count).
	 */
	uint64_t convert(const uint8_t *in, size_t n, uint8_t *out) const
	{
		if (cfg_.w32) {
			return in_ == TxIn::I8 ? convertT<TxIn::I8, true>(in, n, out)
			       : in_ == TxIn::I16 ? convertT<TxIn::I16, true>(in, n, out)
						  : convertT<TxIn::F32, true>(in, n, out);
		}
		return in_ == TxIn::I8 ? convertT<TxIn::I8, false>(in, n, out)
		       : in_ == TxIn::I16 ? convertT<TxIn::I16, false>(in, n, out)
					  : convertT<TxIn::F32, false>(in, n, out);
	}

	template <TxIn K, bool W32>
	uint64_t convertT(const uint8_t *in, size_t n, uint8_t *out) const
	{
		uint64_t clip = 0;
		const int lim = lim_;

		for (size_t k = 0; k < n; k++) {
			int v0, v1;

			if constexpr (K == TxIn::I8) {
				v0 = (int8_t)in[2 * k];
				v1 = (int8_t)in[2 * k + 1];
				if constexpr (W32) {
					v0 *= 4;
					v1 *= 4;
				}
			} else if constexpr (K == TxIn::I16) {
				int16_t s[2];

				std::memcpy(s, in + 4 * k, 4);
				v0 = W32 ? (s[0] >> 6) : (s[0] >> 8);
				v1 = W32 ? (s[1] >> 6) : (s[1] >> 8);
			} else {
				float f[2];

				std::memcpy(f, in + 8 * k, 8);
				/* NaN is 0; beyond +-4 is saturated before the scale; rounded half away from zero */
				f[0] = f[0] == f[0] ? std::max(-4.0f, std::min(4.0f, f[0])) : 0.0f;
				f[1] = f[1] == f[1] ? std::max(-4.0f, std::min(4.0f, f[1])) : 0.0f;
				const float sc = W32 ? 511.0f : 127.0f;

				v0 = (int)(f[0] * sc + (f[0] >= 0.0f ? 0.5f : -0.5f));
				v1 = (int)(f[1] * sc + (f[1] >= 0.0f ? 0.5f : -0.5f));
			}
			clip += (unsigned)((v0 < -lim) | (v0 > lim) | (v1 < -lim) | (v1 > lim));
			v0 = std::max(-lim, std::min(lim, v0));
			v1 = std::max(-lim, std::min(lim, v1));
			if constexpr (W32) {
				const uint32_t w = ((uint32_t)v0 & 0x3ffU) | (((uint32_t)v1 & 0x3ffU) << 10);

				std::memcpy(out + 4 * k, &w, 4); /* little endian host, as the module's other packing */
			} else {
				out[2 * k] = (uint8_t)(int8_t)v0;
				out[2 * k + 1] = (uint8_t)(int8_t)v1;
			}
		}
		return clip;
	}

	const int fd_;
	const std::string label_;
	sockaddr_storage data_{};
	socklen_t dataLen_ = 0;
	TxConfig cfg_;
	TxIn in_ = TxIn::I8;
	uint32_t rate_ = 20, fmt_ = TXP_FMT_IQ8, sb_ = 2;
	int lim_ = 4;

	std::atomic<bool> active_{false}, fwd_{false}, running_{false}, abortReq_{false}, keepSub_{false};
	bool vrtxOwed_ = false; /* under m_: a VRTX the receive stream's hold on the subscription kept back */
	std::atomic<bool> *gLive_ = nullptr, *gGate_ = nullptr; /* half duplex image: the receive stream's view of the sessions */
	std::atomic<int64_t> *gQuiet_ = nullptr;
	std::thread ctl_, snd_;
	mutable std::mutex m_;
	std::mutex lifeM_; /* the threads' creation and join (start, stop); never taken with m_ held */
	std::condition_variable scv_, pcv_, ecv_, ccv_;
	std::mt19937 rng_{std::random_device{}()};
	/* everything below under m_ (the atomics are also read without it) */
	struct txc core_{};
	std::vector<uint8_t> ring_, conv_, pkts_;
	uint64_t head_ = 0, tail_ = 0;
	std::atomic<bool> quit_{false};
	bool restart_ = false, started_ = false, stopSent_ = false, vrtxSent_ = false;
	/* endPending_: END_BURST (or a stop) was asked and the ring is to be drained into the end of the session */
	bool sessionOver_ = false, endPending_ = false, burstReq_ = false;
	uint32_t burstAcks_ = 0; /* END_BURST events (bursts the board has ended) not yet read by readStatus() */
	size_t pwait_ = 0; /* samples of room the writer waits for (0: it does not wait) */
	bool armLogged_ = false, clipLogged_ = false, failLogged_ = false, starving_ = false;
	int64_t tRun_ = 0;
	enum txc_state lastSt_ = TXC_HELLO;
	uint64_t uBase_ = 0, lostBase_ = 0, lateBase_ = 0, resyncBase_ = 0, repU_ = 0, repT_ = 0;
	std::atomic<uint64_t> wrote_{0}, sentPk_{0}, sentWords_{0}, sendErr_{0}, starvedPk_{0}, underSelf_{0},
		clipped_{0};
};

/*
 * The VRT link: the ESP32-S31's VITA 49.2 stream over UDP (vrt=<address>). Three images answer on the port, told
 * apart when the device opens (see the constructor): the receive-only image (receives), the transmit-only image (transmits, VrtTx
 * above) and apps/vrt_49_2, the half duplex image that does both, one at a time, for one subscriber.
 *
 * The half duplex image in one device (hdx_): the receive stream and the transmit stream share this link's socket
 * and subscription. The board stops receiving when the transmit run starts (TXGO) and goes back to it by itself
 * when the run is over, if the subscription is live. So activating the transmit stream PAUSES the receive stream:
 * txBegin() closes a gate (txGate_, txUse_) that drops the board's samples, holds the settings back and does not
 * count the silence as a lost link; the transmit session does not send VRTX at its end (keepSub_), the receive
 * stream's renewals keep the subscription; the first packet of the receive mode after the transmit stream's end
 * opens the gate (a discontinuity, END_BURST for the reader). A receive stream activated while the transmit stream
 * is active is armed (armStreaming()) and starts the same way. Another application is the board's busy answer
 * (VRTB, TXAK code 6): -EBUSY.
 *
 * The board takes no USB requests, so the link answers the module's requests itself:
 *  - GET_INFO, GET_RATES and GET_STATE are made up. The board cannot be asked for its ranges, so
 *    these are the fixed values of the app (radio.c, README): 2200 to 2900 MHz, gain index 0 to 71
 *    (or automatic), the diag16 rates 40 down to 0.64 MS/s and, if the board has it, 80 MS/s (4 bit items, the S31's
 *    4+4 bit mode): the board is asked at open, before the subscription, by a dry run with a validation acknowledge
 *    (discover80(): a clean answer is yes; an answer naming the rate, or none in 250 ms, is no), and a board that
 *    refuses the rate when it is executed is learned from the refusal (applyWant()). No transmit (the transmit side is
 *    VrtTx above). Only the current frequency,
 *    gain and rate are asked of the board (a VITA query-state command, which needs no subscription).
 *  - SET_FREQ, SET_SAMPLE_RATE and SET_RX_GAIN set the want. SET_MODE RX subscribes (VRTS, VRTC +
 *    cookie, VRTS + cookie, VRTK) and sends the want in one command packet (execute and query
 *    state: the board answers with the execution acknowledge, then the query-state acknowledge with
 *    its settings epoch). The epoch goes up by one at every accepted change that restarts the ring
 *    and is in the context of every run: samples count only while the last context carries the
 *    epoch of the last acknowledged command (equality only, no tolerance, no timing). While
 *    streaming a worker thread sends changes (at most 20 commands a second, the latest want
 *    winning) and again what was not acknowledged; a call waits at most 0.5 s. SET_MODE OFF sends
 *    VRTX + cookie. Anything else (bandwidth, correction, digital gain, temperature, calibration)
 *    is refused or absent.
 *  - One thread owns the socket from the start: recvmmsg of up to 64 datagrams, acknowledges to
 *    whoever waits, context packets (rate), signal data repacked into ESDR_BLOCK_BYTES receive
 *    blocks (int8 I,Q is the module's own format; at 80 MS/s the board's items are 4 bit, one byte a sample with I in
 *    the high nibble, and the blocks carry them as they are, ESDR_BLK_4BIT, unpacked when they are read: the item width
 *    is the payload format of the last context, CIF0 bit 15, item sizes 7/7 or 3/3) with the sample index as the block index, from
 *    the packet time (seconds and picoseconds against the rate), so a lost packet is a jump in the
 *    index and the module zero fills or reports it exactly as for the USB link. A restart on the
 *    board (new run, time going back, rate change) jumps the index by more than the module fills
 *    (1M samples) so the reader sees SOAPY_SDR_END_BURST.
 *  - The subscription is renewed four times a second (VRTS + cookie: the board forgets a host after
 *    5 s without one and, flooded, loses most of what it is sent; it takes 60 a second from the
 *    subscriber). The settings are not repeated at that pace. Data and context packets count as
 *    life; 5 s without one is the link gone: a warning, readStream goes on timing out, the
 *    renewals go on, and when the board answers again the settings are sent again.
 *
 * The socket is connect()ed to the board, so only its datagrams arrive, from its port 4992: no
 * inbound firewall rule is needed. The receive buffer is the largest the system grants without
 * root (net.core.rmem_max); SO_RXQ_OVFL counts what the kernel dropped.
 */
class VrtLink : public Link {
public:
	/* "host", "host:port", "[v6]:port", "fe80::1%eth0" (a bare IPv6 address has no port). */
	VrtLink(const std::string &spec, const std::string &portArg, bool takeover = false)
		: takeover_(takeover)
	{
		std::string host = spec, port = portArg.empty() ? "4992" : portArg;

		if (!spec.empty() && spec[0] == '[') {
			size_t e = spec.find(']');

			if (e == std::string::npos) {
				throw std::runtime_error("esdr: vrt=" + spec + ": missing ]");
			}
			host = spec.substr(1, e - 1);
			if (e + 1 < spec.size() && spec[e + 1] == ':') {
				port = spec.substr(e + 2);
			}
		} else if (std::count(spec.begin(), spec.end(), ':') == 1) {
			size_t c = spec.find(':');

			host = spec.substr(0, c);
			port = spec.substr(c + 1);
		}
		label_ = host + ":" + port;
		addrinfo hints{}, *ai = nullptr;

		hints.ai_socktype = SOCK_DGRAM;
		int r = getaddrinfo(host.c_str(), port.c_str(), &hints, &ai);

		if (r != 0) {
			throw std::runtime_error("esdr: vrt=" + spec + ": " + gai_strerror(r));
		}
		/* IPv6 first: link-local, then the other IPv6 addresses, then IPv4 (as vrt_udp). */
		struct Cand {
			sockaddr_storage ss;
			socklen_t len;
			bool v6;
		};
		std::vector<Cand> cands;

		for (int pass = 0; pass < 3; pass++) {
			for (addrinfo *a = ai; a != nullptr; a = a->ai_next) {
				bool v6 = a->ai_family == AF_INET6;
				bool ll = false;

				if (v6) {
					const auto *sa = reinterpret_cast<const sockaddr_in6 *>(a->ai_addr);

					ll = sa->sin6_addr.s6_addr[0] == 0xfe && (sa->sin6_addr.s6_addr[1] & 0xc0) == 0x80;
				}
				if ((pass == 0 && !ll) || (pass == 1 && (!v6 || ll)) || (pass == 2 && v6)) {
					continue;
				}
				Cand c{};

				std::memcpy(&c.ss, a->ai_addr, a->ai_addrlen);
				c.len = a->ai_addrlen;
				c.v6 = v6;
				cands.push_back(c);
			}
		}
		freeaddrinfo(ai);
		/* Each address in turn until one answers (a name may have an AAAA the board does not use). */
		std::string lastFail;
		vrtwire::Ack a, qa;
		int queryRttMs = 0; /* the round trip of the state query that was answered */
		bool up = false;

		for (const Cand &c : cands) {
			int fd = socket(c.ss.ss_family, SOCK_DGRAM, 0);

			if (fd < 0 || connect(fd, reinterpret_cast<const sockaddr *>(&c.ss), c.len) != 0) {
				lastFail = strerror(errno);
				if (fd >= 0) {
					::close(fd);
				}
				continue;
			}
			fd_ = fd;
			stop_ = false;
			/* a cookie is the address's own: one of the candidate before must not pass for this one's */
			haveCookie_ = false;
			cookie_ = 0;
			setupSocket();
			thread_ = std::thread(&VrtLink::rxLoop, this);
			/* What the board runs with now: this also tells that it is there. */
			int got = -2;

			for (int k = 0; k < 3 && (got == -2 || got == -3); k++) {
				const int64_t tq = nowNs();

				got = command(vrtwire::Settings{}, a, qa, 500, false);
				queryRttMs = (int)((nowNs() - tq) / 1000000LL); /* the answered one is the last */
			}
			/*
			 * What the board is, from two answers: a VITA state query (receive-only image and the half duplex
			 * image answer it, the transmit image does not) and the transmit side (probeTx(): a TXAK to a
			 * TXGO, or a TXPO to a TXPG). Silence proves nothing (a board under its rate limit, or a lost
			 * datagram, is silent too), so a side that does not answer is not assumed.
			 *
			 *   query, no transmit side   the receive-only image: receives only (as before)
			 *   transmit side, no query   the transmit-only image: transmits only
			 *   both                      apps/vrt_49_2: half duplex, one at a time, one subscriber
			 */
			bool query = got == 0;
			const bool xmit = probeTx(query);

			/*
			 * A transmit side that answers and a query that did not: the half duplex image answers both, and its
			 * query may only have been lost or over its budget (2 a second from a host that is not the subscriber).
			 * Silence is no proof: three more tries, 0.6 s apart, before this is the transmit image.
			 */
			for (int k = 0; xmit && !query && k < 3; k++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				query = command(vrtwire::Settings{}, a, qa, 500, false) == 0;
			}

			if (query || xmit) {
				hdx_ = query && xmit;
				txOnly_ = xmit && !query;
				if (hdx_) {
					SoapySDR_logf(SOAPY_SDR_INFO,
						      "esdr: vrt using IPv%d; %s is the half duplex image (apps/vrt_49_2): "
						      "it receives and transmits, one at a time",
						      c.v6 ? 6 : 4, label_.c_str());
				} else if (txOnly_) {
					SoapySDR_logf(SOAPY_SDR_INFO,
						      "esdr: vrt using IPv%d; %s answers TXPG: the transmit image "
						      "(the transmit-only image), transmit only",
						      c.v6 ? 6 : 4, label_.c_str());
				} else {
					SoapySDR_logf(SOAPY_SDR_INFO, "esdr: vrt using IPv%d", c.v6 ? 6 : 4);
				}
				up = true;
				peer_ = c.ss;
				peerLen_ = c.len;
				break;
			}
			lastFail = "no answer";
			shutdown();
		}
		if (!up) {
			throw std::runtime_error("esdr: no answer from " + label_ + " (" +
						 std::to_string(cands.size()) + " address(es) tried, IPv6 first; " +
						 lastFail + "; the board listens on UDP port 4992)");
		}
		/* 80 MS/s is offered if the board runs it now, or says it takes it (a board that only transmits does not receive). */
		if (qa.state.hasRate && (uint32_t)std::lround(qa.state.rateHz) == RATE_4BIT) {
			no80_ = false;
			probeNo80_ = false;
		} else if (!txOnly_) {
			discover80(queryRttMs);
		}
		/*
		 * The queried centre includes the crystal correction's residual (under 500 Hz of the
		 * kHz plan): to a whole kHz, so that it does not drift at each open.
		 */
		if (qa.state.hasFreq && qa.state.freqHz >= (double)FREQ_MIN && qa.state.freqHz <= (double)FREQ_MAX) {
			wantFreq_ = (uint64_t)std::llround(qa.state.freqHz / 1000.0) * 1000ULL;
		}
		if (qa.state.hasRate && qa.state.rateHz >= 1.0 && qa.state.rateHz <= 1e9 &&
		    rateOk((uint32_t)std::lround(qa.state.rateHz))) {
			wantRate_ = (uint32_t)std::lround(qa.state.rateHz);
		}
		if (qa.state.hasGain && qa.state.gain >= -1 && qa.state.gain <= (int)GAIN_MAX) {
			wantGain_ = qa.state.gain;
		}
		if (wantFreq_ < FREQ_MIN || wantFreq_ > FREQ_MAX) {
			wantFreq_ = 2412000000ULL;
		}
		goodFreq_ = wantFreq_;
		goodRate_ = wantRate_;
		goodGain_ = wantGain_;
		goodEpoch_ = qa.state.epoch;
		goodValid_ = qa.state.hasEpoch;
		if (!qa.state.hasEpoch && !txOnly_) {
			SoapySDR_logf(SOAPY_SDR_WARNING,
				      "esdr: %s reports no settings epoch: its firmware is too old for this module",
				      label_.c_str());
		}
		worker_ = std::thread(&VrtLink::workerLoop, this);
		tx_ = std::make_unique<VrtTx>(fd_, peer_, peerLen_, label_);
		if (hdx_) {
			tx_->attachGate(&txLive_, &txGate_, &txQuietNs_);
		}
		txFwd_ = tx_.get();
	}

	~VrtLink() override
	{
		if (tx_) {
			tx_->stop();
		}
		stopStreaming();
		{
			std::lock_guard<std::mutex> g(cfgm_);

			stopW_ = true;
			wcv_.notify_all();
		}
		if (worker_.joinable()) {
			worker_.join();
		}
		shutdown();
	}

	int ctrlIn(uint8_t req, void *data, uint16_t len) override
	{
		uint8_t tmp[sizeof(esdr_info) + 64] = {0};
		size_t n = 0;

		if (req == ESDR_REQ_GET_INFO) {
			esdr_info i{};

			i.magic = ESDR_INFO_MAGIC;
			i.proto_version = ESDR_PROTO_VERSION;
			i.info_size = sizeof(i);
			snprintf(i.firmware, sizeof(i.firmware), hdx_ ? "vrt_49_2 vrt %s" : "receive-only vrt %s", label_.c_str());
			i.freq_min_hz = FREQ_MIN;
			i.freq_max_hz = FREQ_MAX;
			i.rx_rate_max_hz = ratesOffered()[0];
			i.rx_rate_count = 1;
			i.rx_gain_max = GAIN_MAX;
			i.tx_gain_max = 0;
			i.block_bytes = ESDR_BLOCK_BYTES;
			i.full_scale16 = 128;
			i.caps = ESDR_CAP_RATE_LIST;
			std::memcpy(tmp, &i, sizeof(i));
			n = sizeof(i);
		} else if (req == ESDR_REQ_GET_RATES) {
			/* all of them, or without 80 MS/s once the board has refused it (applyWant) */
			const uint32_t *r = ratesOffered();

			n = (sizeof(RATES) / sizeof(RATES[0]) - (size_t)(r - RATES)) * sizeof(RATES[0]);
			std::memcpy(tmp, r, n);
		} else if (req == ESDR_REQ_GET_STATE) {
			esdr_state st{};
			std::lock_guard<std::mutex> g(cfgm_);

			st.mode = streaming_ ? ESDR_MODE_RX : ESDR_MODE_OFF;
			st.bits = 8;
			st.rx_gain = wantGain_ < 0 ? ESDR_GAIN_AUTO : (uint16_t)wantGain_;
			st.freq_hz = st.center_hz = wantFreq_;
			st.sample_rate_hz = wantRate_;
			st.bandwidth_hz = wantRate_;
			std::memcpy(tmp, &st, sizeof(st));
			n = sizeof(st);
		} else {
			return -ENOTSUP;
		}
		n = std::min<size_t>(n, len);
		std::memcpy(data, tmp, n);
		return (int)n;
	}

	int ctrlOut(uint8_t req, uint16_t value, const void *data, uint16_t len) override
	{
		vrtwire::Settings s;

		switch (req) {
		case ESDR_REQ_SET_MODE:
			if ((value & ~ESDR_MODE_F_DRAIN) == ESDR_MODE_OFF) {
				stopStreaming();
				return 0;
			}
			return (value == ESDR_MODE_RX) ? startStreaming() : -ENOTSUP;
		case ESDR_REQ_SET_FREQ: {
			uint64_t hz = 0;

			if (len < 8 || data == nullptr) {
				return -EINVAL;
			}
			std::memcpy(&hz, data, 8); /* little endian host */
			if (hz < FREQ_MIN || hz > FREQ_MAX) {
				SoapySDR_logf(SOAPY_SDR_WARNING,
					      "esdr: %llu Hz is outside the board's 2200 to 2900 MHz",
					      (unsigned long long)hz);
				return -EINVAL;
			}
			s.hasFreq = true;
			s.freqHz = (double)hz;
			return applySetting(s) < 0 ? -EIO : len;
		}
		case ESDR_REQ_SET_SAMPLE_RATE: {
			uint32_t hz = 0;

			if (len < 4 || data == nullptr) {
				return -EINVAL;
			}
			std::memcpy(&hz, data, 4);
			if (!rateOk(hz)) {
				return -EINVAL;
			}
			s.hasRate = true;
			s.rateHz = (double)hz;
			return applySetting(s) < 0 ? -EIO : len;
		}
		case ESDR_REQ_SET_RX_GAIN: {
			int g = value == ESDR_GAIN_AUTO ? -1 : (int)value;

			if (g > (int)GAIN_MAX) {
				return -EINVAL;
			}
			s.hasGain = true;
			s.gain = g;
			return applySetting(s) < 0 ? -EIO : 0;
		}
		case ESDR_REQ_SET_FORMAT:
			/* The board's samples are 8 bit I,Q, and 4 bit ones at 80 MS/s: it takes no setting of the item width
			 * (the rate says it, and the context says which), so 4 (bits=4 device argument) is no refusal either. */
			return value == 8 || value == 4 ? 0 : -EINVAL;
		default:
			/* Bandwidth (the board picks it), correction, digital gain, calibration, ... */
			return -ENOTSUP;
		}
	}

	int writeSamples(const uint8_t *, size_t, long) override { return -1; }

	/* Transmit (the transmit-only image): the stream's own calls, not the Link's. */
	VrtTx &tx() { return *tx_; }
	/* The board answers the cookie handshake but takes no commands: the transmit image. */
	bool txOnly() const { return txOnly_; }
	/* The board receives and transmits, one at a time (apps/vrt_49_2). */
	bool hdx() const { return hdx_; }
	/* Changes of the rate list so far (it loses 80 MS/s when the board refuses it). */
	unsigned ratesGen() const { return ratesGen_; }

	/*
	 * Half duplex image, called by the device around its transmit stream. The board stops receiving when the
	 * run starts (TXGO) and goes back to it by itself when the run is over and the subscription is still live,
	 * so for the receive stream of this device (if there is one) it is a pause: nothing is taken from the wire
	 * while the transmit stream is active, no settings are sent, and the first packet of the board's receive
	 * mode after the transmit stream's end opens the stream again. Both ends are no-ops on other images.
	 */
	void txBegin()
	{
		if (!hdx_) {
			return;
		}
		/* With the start of a receive stream (modeM_ is held there for all of it), so that one of the two decides first:
		 * the receive stream is running when this closes the gate (and has the subscription), or it finds the transmit
		 * stream in use and is armed. */
		std::lock_guard<std::mutex> m(modeM_);
		const bool rx = streaming_;

		tx_->setKeepSub(rx);
		txUse_ = true;
		txLive_ = true;
		txGate_ = true;
		if (rx) {
			SoapySDR_logf(SOAPY_SDR_INFO,
				      "esdr: the board transmits: the receive stream of this device pauses (half duplex) "
				      "and resumes when the transmit stream is deactivated");
		}
	}

	/* No lock but rxm_: also the path of an activation that is abandoned. */
	void txEnd()
	{
		if (!hdx_) {
			return;
		}
		std::lock_guard<std::mutex> g(rxm_);

		txUse_ = false;
		txLive_ = false;
		txQuietNs_ = nowNs();
		lastRx_ = Clock::now(); /* the silence of the board counts from here */
		gone_ = false;
	}

	/* A receive stream that was armed behind a transmit activation that failed busy has no board: a read says so. */
	int rxFailure() const { return rxFail_; }

	void startRx(RxFn fn) override
	{
		std::lock_guard<std::mutex> g(rxm_);

		fn_ = std::move(fn);
		resetRun();
	}

	void stopRx() override
	{
		std::lock_guard<std::mutex> g(rxm_);

		fn_ = nullptr;
		blkN_ = 0;
	}

	std::string serial() const override { return "vrt:" + label_; }

	std::vector<std::string> sensorKeys() const override
	{
		std::vector<std::string> keys = {"vrt_link_up",         "vrt_packets",        "vrt_lost_packets",
						 "vrt_lost_samples",    "vrt_board_dropped_samples", "vrt_kernel_drops",
						 "vrt_late_packets",    "vrt_restarts",       "vrt_rf_hz", "vrt_bad_packets"};

		if (txOnly_) {
			keys = VrtTx::sensorKeys();
		} else if (hdx_) {
			for (const std::string &k : VrtTx::sensorKeys()) {
				keys.push_back(k);
			}
		}
		return keys;
	}

	bool readSensor(const std::string &key, std::string &out) const override
	{
		uint64_t v;

		if (tx_ && tx_->sensor(key, v)) {
			out = std::to_string(v);
			return true;
		}
		if (key == "vrt_link_up") {
			v = (streaming_ && !gone_ && !busy_) ? 1 : 0;
		} else if (key == "vrt_packets") {
			v = packets_;
		} else if (key == "vrt_lost_packets") {
			v = pktsLost_;
		} else if (key == "vrt_lost_samples") {
			v = netLossSamples_;
		} else if (key == "vrt_board_dropped_samples") {
			v = boardLossSamples_;
		} else if (key == "vrt_kernel_drops") {
			v = kernelDrops_;
		} else if (key == "vrt_late_packets") {
			v = late_;
		} else if (key == "vrt_restarts") {
			v = restarts_;
		} else if (key == "vrt_rf_hz") {
			v = ctxFreq_;
		} else if (key == "vrt_bad_packets") {
			v = bad_;
		} else {
			return false;
		}
		out = std::to_string(v);
		return true;
	}

	std::string statusLine() const override
	{
		char b[256];

		snprintf(b, sizeof(b),
			 "vrt: %llu packets, lost %llu packets / %llu samples, board dropped %llu "
			 "samples, kernel dropped %llu, late %llu, restarts %llu, bad %llu, link lost %llu times",
			 (unsigned long long)packets_, (unsigned long long)pktsLost_,
			 (unsigned long long)netLossSamples_, (unsigned long long)boardLossSamples_,
			 (unsigned long long)kernelDrops_, (unsigned long long)late_,
			 (unsigned long long)restarts_, (unsigned long long)bad_,
			 (unsigned long long)linkLost_);
		return b;
	}

private:
	/* The app's fixed values (apps/vrt_49_2/src/rx_radio.c and README). */
	static constexpr uint64_t FREQ_MIN = 2200000000ULL, FREQ_MAX = 2900000000ULL;
	static constexpr unsigned GAIN_MAX = 71;
	static constexpr uint32_t RATES[16] = {80000000, 40000000, 20000000, 16000000, 10000000, 8000000,
					       5000000,  4000000,  3200000,  2500000,  2000000,
					       1600000,  1250000,  1000000,  800000,    640000};
	static constexpr size_t MAX_PAIRS = ESDR_BLOCK_PAYLOAD / 2U;
	/* More than the module zero fills (1M samples): it reports the jump as a loss. */
	static constexpr uint64_t DISCONT = 1U << 20;
	static constexpr double SILENT_S = 5.0;

	using Clock = std::chrono::steady_clock;

	static int64_t nowNs()
	{
		return std::chrono::duration_cast<std::chrono::nanoseconds>(
			       Clock::now().time_since_epoch()).count();
	}

	/* The 80 MS/s mode is the S31's 4+4 bit one: a board image without it refuses the rate (the link learns that from the
	 * refusal, applyWant(), and offers 40 MS/s and below from then on: the nearest rate of a request is 40 MS/s). */
	static constexpr uint32_t RATE_4BIT = 80000000U;
	/* The error word of a field the board refuses as out of range (VRT_WEF_PARAMETER_OUT_OF_RANGE). */
	static constexpr uint32_t WEF_OUT_OF_RANGE = 0x10000000U;
	/* How long the open waits for the answer to the probe for 80 MS/s (a board without it may not answer at all): at least this,
	 * or twice the round trip of the state query before it, and at most the other. */
	static constexpr int PROBE_MS = 250, PROBE_MAX_MS = 500;

	const uint32_t *ratesOffered() const { return no80_ ? RATES + 1 : RATES; }

	bool rateOk(uint32_t hz) const
	{
		return std::find(ratesOffered(), std::end(RATES), hz) != std::end(RATES);
	}

	void setupSocket()
	{
		/* As much as the system grants: 256 MiB down; Linux clamps to rmem_max (doubled). */
		for (int mb = 256; mb >= 1; mb /= 2) {
			int sz = mb << 20;

			if (setsockopt(fd_, SOL_SOCKET, SO_RCVBUFFORCE, &sz, sizeof(sz)) == 0 ||
			    setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz)) == 0) {
				break;
			}
		}
		socklen_t ol = sizeof(rcvbuf_);

		getsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &rcvbuf_, &ol);
		int one = 1;

		setsockopt(fd_, SOL_SOCKET, SO_RXQ_OVFL, &one, sizeof(one));
		timeval tv{0, 100000};

		setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		lastKernel_ = 0; /* the socket's drop count starts at 0 */
		SoapySDR_logf(SOAPY_SDR_INFO, "esdr: vrt %s, receive buffer %d KiB%s", label_.c_str(),
			      rcvbuf_ / 1024,
			      rcvbuf_ < (8 << 20) ? " (small: raise net.core.rmem_max for 20 MS/s and up)" : "");
	}

	void shutdown()
	{
		stop_ = true;
		if (thread_.joinable()) {
			thread_.join();
		}
		if (fd_ >= 0) {
			::close(fd_);
			fd_ = -1;
		}
	}

	/*
	 * True when the board has the transmit side (apps/vrt_49_2, the half duplex image, or the older transmit-only one). Two ways to know, both
	 * positive answers:
	 *
	 *  - A TXAK to a TXGO sent with the cookie of this socket but before subscribing: such a host is not the
	 *    subscriber, so nothing starts, and the board answers "not the subscriber" (code 6), whether it is idle or
	 *    another host has it. This also works for a board another application is using.
	 *  - A TXPO to a TXPG after the subscription (the transmit image only: its subscription starts nothing).
	 *    Not tried when the board answered a state query, whose subscription would start a receive stream, and
	 *    that is what the receive-only image and the half duplex image do.
	 */
	bool probeTx(bool queryAnswered)
	{
		uint8_t b[32];
		uint64_t ck;

		txpoSeen_ = false;
		txakSeen_ = false;
		for (int k = 0; k < 10 && !haveCookie_; k++) {
			if (k % 4 == 0) {
				sendRaw("VRTS", 4);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		if (!haveCookie_) {
			return false;
		}
		for (int k = 0; k < 4 && !txakSeen_; k++) {
			struct txp_go go = {};

			ck = cookie_;
			std::memcpy(go.cookie, &ck, 8);
			/* rate 0: even a subscriber's TXGO would be refused (code 2), nothing can start; a stranger's is code 6 */
			go.rate_msps = 0;
			go.fmt = TXP_FMT_IQ8;
			go.nonce = 0x7e570000U + (uint32_t)k;
			int n = txp_go_put(b, sizeof(b), &go);

			if (n > 0) {
				sendRaw(b, (size_t)n);
			}
			for (int w = 0; w < 10 && !txakSeen_; w++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
		}
		if (txakSeen_) {
			return true;
		}
		if (queryAnswered) {
			return false;
		}
		/* subscribe (the cookie may be renewed meanwhile: take the latest), ping, wait up to 0.5 s */
		for (int k = 0; k < 10 && !txpoSeen_; k++) {
			ck = cookie_;
			std::memcpy(b, "VRTS", 4);
			std::memcpy(b + 4, &ck, 8);
			sendRaw(b, 12);
			struct txp_ping pg = {};

			std::memcpy(pg.cookie, &ck, 8);
			pg.seq = (uint32_t)k;
			pg.t_ns = (uint64_t)nowNs();
			int n = txp_pg_put(b, sizeof(b), &pg);

			if (n > 0) {
				sendRaw(b, (size_t)n);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		ck = cookie_;
		std::memcpy(b, "VRTX", 4);
		std::memcpy(b + 4, &ck, 8);
		sendRaw(b, 12);
		return txpoSeen_;
	}

	/* False when the kernel refused the datagram (no route, permission, size, ...). */
	bool sendRaw(const void *p, size_t n)
	{
		if (::send(fd_, p, n, 0) >= 0) {
			return true;
		}
		sendErr_ = errno;
		return false;
	}

	/*
	 * Ask the board whether it has 80 MS/s, before any subscription and without changing anything: a dry run (the action
	 * mode that applies nothing) with a validation acknowledge, the rate 80e6 and the 4 bit payload format. A board with
	 * the mode answers a validation acknowledge with no errors; one without it names the rate or the format as out of range;
	 * the board of before this probe does not answer a command of a host that is not the subscriber. The datagram is sent
	 * at the start and again halfway (a lost one); waitMs is the whole wait. 0: it has it, 1: it refuses, 2: no answer.
	 */
	int probe80(int waitMs)
	{
		std::lock_guard<std::mutex> cg(cmdm_);
		uint8_t pkt[vrtwire::CMD_MAX_BYTES];
		uint32_t id = ++msgId_;
		size_t n = vrtwire::buildProbe80(pkt, sizeof(pkt), id);
		std::unique_lock<std::mutex> lk(ackm_);

		pendId_ = id;
		gotV_ = false;
		lk.unlock();
		bool sent = sendRaw(pkt, n);

		lk.lock();
		bool done = sent && ackcv_.wait_for(lk, std::chrono::milliseconds(waitMs / 2), [&] { return gotV_; });

		if (sent && !done) {
			lk.unlock();
			sendRaw(pkt, n);
			lk.lock();
			done = ackcv_.wait_for(lk, std::chrono::milliseconds(waitMs - waitMs / 2), [&] { return gotV_; });
		}
		pendId_ = 0;
		if (!done) {
			return 2;
		}
		return ackV_.errors || ackV_.errRate || ackV_.errFormat || ackV_.errOther || ackV_.errFreq || ackV_.errGain ? 1 : 0;
	}

	/*
	 * The rates the board offers, from what it says to the probe (above): 80 MS/s only if it takes it. It waits for the
	 * answer PROBE_MS, or twice the round trip of the state query that has just been answered (a slow link), at most
	 * PROBE_MAX_MS.
	 */
	void discover80(int queryRttMs)
	{
		const int waitMs = std::min(PROBE_MAX_MS, std::max(PROBE_MS, 2 * queryRttMs));
		const int64_t t0 = nowNs();
		const int r = probe80(waitMs);
		const int ms = (int)((nowNs() - t0) / 1000000LL);

		no80_ = probeNo80_ = r != 0;
		if (r == 0) {
			SoapySDR_logf(SOAPY_SDR_INFO, "esdr: %s offers 80 MS/s (4 bit items) (probe: %d ms of up to %d ms)",
				      label_.c_str(), ms, waitMs);
		} else {
			SoapySDR_logf(SOAPY_SDR_INFO,
				      "esdr: %s has no 80 MS/s (%s): its rates are 40 MS/s and below (probe: %d ms of up to %d ms)",
				      label_.c_str(), r == 1 ? "it refuses the rate" : "no answer to the probe, a firmware without it", ms,
				      waitMs);
		}
	}

	/*
	 * One command packet. With settings (needExec): the execution acknowledge and, unless it
	 * refuses, the query-state acknowledge with the epoch after the command; without (a query
	 * only): the query-state acknowledge. 0, -1 refused, -2 no (complete) answer, -3 the kernel
	 * refused to send it.
	 */
	int command(const vrtwire::Settings &s, vrtwire::Ack &execAck, vrtwire::Ack &qAck, int waitMs,
		    bool needExec)
	{
		std::lock_guard<std::mutex> cg(cmdm_);
		uint8_t pkt[vrtwire::CMD_MAX_BYTES];
		uint32_t id = ++msgId_;
		size_t n = vrtwire::buildCommand(pkt, sizeof(pkt), id, s);
		std::unique_lock<std::mutex> lk(ackm_);

		pendId_ = id;
		gotExec_ = gotQ_ = false;
		lastCmdNs_ = nowNs();
		lk.unlock();
		if (!sendRaw(pkt, n)) {
			lk.lock();
			pendId_ = 0;
			return -3;
		}
		lk.lock();
		auto refused = [&] { return gotExec_ && (ackE_.errors || !ackE_.executed); };
		bool done = ackcv_.wait_for(lk, std::chrono::milliseconds(waitMs), [&] {
			return needExec ? (gotExec_ && (refused() || gotQ_)) : gotQ_;
		});

		pendId_ = 0;
		if (!done) {
			return -2;
		}
		if (gotExec_) {
			execAck = ackE_;
		}
		if (gotQ_) {
			qAck = ackQ_;
		}
		/* The board marks a refusal by leaving out "executed" (ctl.c: errors only when asked for). */
		return refused() ? -1 : 0;
	}

	/*
	 * The settings, as the board's settings epoch lets them be known (no tolerance, no timing guess):
	 *
	 *  - want (wantFreq_ ...): what the application asked for last.
	 *  - good (goodFreq_ ..., goodEpoch_): what the board acknowledged for the last command, exactly
	 *    as sent, and the epoch its query-state acknowledge carried: the epoch of the run those
	 *    settings make. The board's epoch goes up by one at every accepted change that restarts the
	 *    ring, so equal epochs mean equal settings. goodValid_ is false when that is not known (a
	 *    reboot, the link gone, a command not acknowledged).
	 *  - in force (inForce_): good is valid and the last context carries good's epoch (compared mod
	 *    256, only for equality): its samples are those of the settings in good. Only then do
	 *    samples count.
	 *
	 * One worker thread sends the commands, never faster than 20 a second, the latest want winning
	 * (a drag does not queue), and again, until acknowledged, what was not. A call of the module sets
	 * the want and waits at most 0.5 s for its outcome; while the link is gone or the stream taken it
	 * only keeps the want, and the worker sends it when the link is back.
	 */
	struct Want {
		uint64_t freq;
		uint32_t rate;
		int gain;
		bool operator==(const Want &o) const { return freq == o.freq && rate == o.rate && gain == o.gain; }
		bool operator!=(const Want &o) const { return !(*this == o); }
	};

	/* All under cfgm_. */
	Want getWantL() const { return {wantFreq_, wantRate_, wantGain_}; }
	Want getGoodL() const { return {goodFreq_, goodRate_, goodGain_}; }

	Want getWant()
	{
		std::lock_guard<std::mutex> g(cfgm_);

		return getWantL();
	}

	/* The wanted fields of s (the module's request); the generation of the want. */
	uint64_t putWant(const vrtwire::Settings &s)
	{
		std::lock_guard<std::mutex> g(cfgm_);

		if (s.hasFreq) {
			wantFreq_ = (uint64_t)s.freqHz;
		}
		if (s.hasRate) {
			wantRate_ = (uint32_t)s.rateHz;
		}
		if (s.hasGain) {
			wantGain_ = s.gain;
		}
		return ++wantGen_;
	}

	void kickWorker()
	{
		std::lock_guard<std::mutex> g(cfgm_);

		wcv_.notify_all();
	}

	/* The settings of the board are not known (a reboot, a gap in the link): send them again. */
	void markGoodUnknown()
	{
		{
			std::lock_guard<std::mutex> g(cfgm_);

			goodValid_ = false;
		}
		kickWorker();
	}

	void setHold(bool on)
	{
		std::lock_guard<std::mutex> g(cfgm_);

		holdUntilGood_ = on;
	}

	/* inForce_ from good and the last context (rxm_ held). */
	void recomputeInForceR()
	{
		std::lock_guard<std::mutex> g(cfgm_);

		/* After a pause the samples are those of the settings that were asked for meanwhile: not before the board took them */
		if (holdUntilGood_ && getWantL() == getGoodL()) {
			holdUntilGood_ = false;
		}
		inForce_ = goodValid_ && ctxHaveEpoch_ && ctxEpoch_ == goodEpoch_ && !holdUntilGood_;
	}

	static std::string wefText(uint32_t code)
	{
		char b[48];

		snprintf(b, sizeof(b), "%s (0x%08x)",
			 code == 0x10000000U ? "out of range" : code == 0x80000000U ? "not executed"
			 : code == 0x40000000U ? "device failure" : code == 0x20000000U ? "not accepted"
			 : code == 0x04000000U ? "value invalid" : "error word", code);
		return b;
	}

	/* Say why the board refused: the fields it names (the request asked for them), what was sent. */
	void logRefusal(const vrtwire::Settings &s, const vrtwire::Ack &a)
	{
		std::string why;

		if (a.errFreq) {
			why += " frequency: " + wefText(a.codeFreq) + ";";
		}
		if (a.errGain) {
			why += " gain: " + wefText(a.codeGain) + ";";
		}
		if (a.errRate) {
			why += " sample rate: " + wefText(a.codeRate) + ";";
		}
		if (a.errFormat) {
			why += " payload format: " + wefText(a.codeFormat) + ";";
		}
		if (a.errOther) {
			why += " another field;";
		}
		if (why.empty()) {
			why = a.errors ? " errors flagged, no field named;" : " not executed, no error field;";
		}
		std::string sent;
		char b[64];

		if (s.hasFreq) {
			snprintf(b, sizeof(b), " %.0f Hz", s.freqHz);
			sent += b;
		}
		if (s.hasGain) {
			snprintf(b, sizeof(b), " gain %d", s.gain);
			sent += b;
		}
		if (s.hasRate) {
			snprintf(b, sizeof(b), " %.0f S/s", s.rateHz);
			sent += b;
		}
		SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: the board refused the settings (sent:%s):%s",
			      sent.c_str(), why.c_str());
	}

	vrtwire::Settings settingsOf(const Want &w) const
	{
		vrtwire::Settings s;

		s.hasFreq = s.hasGain = s.hasRate = true;
		s.freqHz = (double)w.freq;
		s.gain = w.gain;
		s.rateHz = (double)w.rate;
		return s;
	}

	vrtwire::Settings allSettings()
	{
		return settingsOf(getWant());
	}

	/*
	 * Send w and wait for both acknowledges: 0 (taken: good and its epoch are updated), -1 refused
	 * (logged), -2 no (complete) answer, -3 the kernel refused to send, -4 the board reports no
	 * epoch, -5 the board refused 80 MS/s (and is known not to have it now) while the application had stored
	 * another rate: nothing is refused of what is wanted, that is what is sent next.
	 */
	int applyWant(const Want &asked, int waitMs)
	{
		vrtwire::Ack e, q;
		Want w = asked;
		int r;

		if (w.rate == RATE_4BIT && no80_) {
			/* The board refuses 80 MS/s (learned below): a caller that holds the want from before (the activation's retries) sends
			 * the rate that replaced it, and the want is that too. */
			w.rate = RATES[1];
			std::lock_guard<std::mutex> g(cfgm_);

			if (wantRate_ == asked.rate) {
				wantRate_ = w.rate;
			}
		}
		vrtwire::Settings s = settingsOf(w);

		cmdInFlight_ = true;
		r = command(s, e, q, waitMs, true);
		if (r == -1 && w.rate == RATE_4BIT && !no80_ && e.errRate && (e.codeRate & WEF_OUT_OF_RANGE) != 0U && !e.errFreq &&
		    !e.errGain) {
			/*
			 * A board image without the 4+4 bit mode refuses 80 MS/s as out of range (a query cannot tell: it lists no
			 * rates; this is the first time the link sends the rate, at the activation or while streaming). Learn it,
			 * take the next rate down, which is what the nearest rate of such a request was before 80 MS/s, and send
			 * that, unless the application has set another rate meanwhile: its want is the worker's next. The want
			 * changes before the list does.
			 */
			Want w2 = w;
			bool mine;

			w2.rate = RATES[1];
			{
				std::lock_guard<std::mutex> g(cfgm_);

				mine = wantRate_ == w.rate;
				if (mine) {
					wantRate_ = w2.rate;
				}
				no80_ = true;
				ratesGen_++;
			}
			SoapySDR_logf(SOAPY_SDR_WARNING,
				      "esdr: the board refuses 80 MS/s (an image without the 4+4 bit mode): its rates are 40 MS/s "
				      "and below%s", mine ? ", using 40 MS/s" : "");
			if (mine) {
				return applyWant(w2, waitMs);
			}
			/* A newer want is stored: not a refusal of it, the caller sends it (the worker's next pass, the activation's next
			 * round). */
			cmdInFlight_ = false;
			return -5;
		}
		if (r == 0 && !q.state.hasEpoch) {
			r = -4;
		}
		if (r == 0) {
			/*
			 * rxm_ before the good epoch moves: onRunFailed() reads that epoch and sets rxFail_ under rxm_ too, so it either
			 * ran before (its -EIO is the failure of the run before, and the clear below follows it) or runs after (and
			 * ignores a failed context of the run before: its epoch is not the good one any more). The settings are taken, the
			 * failure of the run before is not that of this one: the board says so again if it is.
			 */
			std::lock_guard<std::mutex> g(rxm_);
			{
				std::lock_guard<std::mutex> gc(cfgm_);

				goodFreq_ = w.freq;
				goodRate_ = w.rate;
				goodGain_ = w.gain;
				goodEpoch_ = q.state.epoch;
				goodValid_ = true;
			}
			int failed = -EIO;

			rxFail_.compare_exchange_strong(failed, 0);
			seenGood_ = false;
			mismatchSinceNs_ = 0;
			recomputeInForceR();
		} else if (r == -1) {
			logRefusal(s, e);
		} else if (r == -2 || r == -3) {
			/*
			 * Not known whether the board took it (the acknowledge may be what was lost): what it
			 * runs is unknown until a command is acknowledged, and what is wanted is sent again.
			 */
			{
				std::lock_guard<std::mutex> g(cfgm_);

				goodValid_ = false;
			}
			std::lock_guard<std::mutex> g(rxm_);

			recomputeInForceR();
		}
		cmdInFlight_ = false;
		return r;
	}

	/*
	 * A refusal (or a command that could not be sent): the want goes back to good, unless the
	 * application has set something since (gen is the want that was sent): its set wins, nothing
	 * is undone under it. With good unknown the board is asked what it runs.
	 */
	void afterRefusal(uint64_t gen)
	{
		bool valid;
		{
			std::lock_guard<std::mutex> g(cfgm_);

			valid = goodValid_;
		}
		if (!valid) {
			vrtwire::Ack e, q;

			cmdInFlight_ = true;
			int r = command(vrtwire::Settings{}, e, q, 500, false);

			cmdInFlight_ = false;
			if (r == 0 && q.state.hasEpoch && q.state.hasFreq && q.state.hasRate && q.state.hasGain &&
			    q.state.freqHz >= (double)FREQ_MIN && q.state.freqHz <= (double)FREQ_MAX &&
			    q.state.rateHz >= 1.0 && q.state.rateHz <= 1e9 && q.state.gain >= -1 &&
			    q.state.gain <= (int)GAIN_MAX) {
				std::lock_guard<std::mutex> g(cfgm_);

				/* the board's centre to a whole kHz (the correction's residual is below 500 Hz) */
				goodFreq_ = (uint64_t)std::llround(q.state.freqHz / 1000.0) * 1000ULL;
				goodRate_ = (uint32_t)std::lround(q.state.rateHz);
				goodGain_ = q.state.gain;
				goodEpoch_ = q.state.epoch;
				goodValid_ = true;
			}
		}
		{
			std::lock_guard<std::mutex> g(cfgm_);

			if (goodValid_ && wantGen_ == gen) {
				wantFreq_ = goodFreq_;
				wantRate_ = goodRate_;
				wantGain_ = goodGain_;
			}
		}
		std::lock_guard<std::mutex> g(rxm_);

		seenGood_ = false;
		recomputeInForceR();
	}

	/*
	 * A change of the application: the want first, then the worker sends it. Waits at most 0.5 s
	 * for the outcome (an answer by the board); while the link is gone, taken by another host or the
	 * stream not running it only keeps the want. Refused: -EIO (the want is back at good).
	 */
	int applySetting(const vrtwire::Settings &s)
	{
		uint64_t gen = putWant(s);

		if (!streaming_ || gone_ || busy_ || txGate_) {
			return 0; /* only the want is kept: the worker sends it when the board is back */
		}
		std::unique_lock<std::mutex> lk(cfgm_);

		wcv_.notify_all();
		wcv_.wait_for(lk, std::chrono::milliseconds(500),
			      [&] { return doneGen_ >= gen || refusedGen_ == gen || wantGen_ > gen || !streaming_; });
		return refusedGen_ == gen ? -EIO : 0;
	}

	bool workPendingL() const
	{
		return wantGen_ != doneGen_ || !goodValid_ || getWantL() != getGoodL();
	}

	/* The only sender of settings while the stream runs. */
	void workerLoop()
	{
		int64_t lastStart = 0;
		int fails = 0;
		std::unique_lock<std::mutex> lk(cfgm_);

		while (!stopW_) {
			wcv_.wait_for(lk, std::chrono::milliseconds(200),
				      [&] { return stopW_ || (workPendingL() && streaming_ && !busy_ && !txGate_); });
			if (stopW_) {
				break;
			}
			if (!(workPendingL() && streaming_ && !busy_ && !txGate_)) {
				continue;
			}
			/* At most 20 commands a second; what is set meanwhile is what goes. */
			int64_t wait = lastStart + 50000000LL - nowNs();

			if (wait > 0) {
				wcv_.wait_for(lk, std::chrono::nanoseconds(wait), [&] { return stopW_; });
				continue;
			}
			Want w = getWantL();
			uint64_t gen = wantGen_;

			if (goodValid_ && w == getGoodL()) {
				doneGen_ = gen;
				wcv_.notify_all();
				continue;
			}
			lastStart = nowNs();
			lk.unlock();
			int r = applyWant(w, 500);

			lk.lock();
			if (r == 0) {
				fails = 0;
				doneGen_ = gen;
			} else if (r == -2 || r == -3) {
				/*
				 * No (complete) answer, or not sent: the wanted value stays and is sent again
				 * (the command is idempotent), 3 tries a second at first, then every 2 s. Also
				 * while the link is gone: the board may only be waiting for the next request.
				 */
				if (r == -3) {
					SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: cannot send to %s: %s",
						      label_.c_str(), strerror(sendErr_));
				}
				if (++fails == 8) {
					SoapySDR_logf(SOAPY_SDR_WARNING,
						      "esdr: no acknowledge from %s: still trying", label_.c_str());
				}
				if (fails >= 8) {
					wcv_.wait_for(lk, std::chrono::milliseconds(1500), [&] { return stopW_; });
				}
			} else if (r == -5) {
				/* 80 MS/s refused and a newer want stored: not done with this one (doneGen_ stays), the next pass sends the newer */
				fails = 0;
			} else {
				fails = 0;
				if (r == -4) {
					SoapySDR_logf(SOAPY_SDR_WARNING,
						      "esdr: the board reports no settings epoch (firmware too old?)");
				}
				lk.unlock();
				afterRefusal(gen);
				lk.lock();
				doneGen_ = gen;
				if (wantGen_ == gen) {
					refusedGen_ = gen;
				}
			}
			wcv_.notify_all();
		}
	}

	/*
	 * "VRTS" + cookie (or "VRTT" to take over), "VRTS" alone while there is no cookie. Under
	 * subm_ with the stop: a renewal never follows the VRTX (the stop wins).
	 */
	bool sendSub(bool takeover = false)
	{
		std::lock_guard<std::mutex> g(subm_);
		uint8_t b[12];

		if (!subscribing_) {
			return true;
		}
		memcpy(b, takeover && haveCookie_ ? "VRTT" : "VRTS", 4);
		if (!haveCookie_) {
			return sendRaw(b, 4);
		}
		uint64_t ck = cookie_;

		memcpy(b + 4, &ck, 8);
		return sendRaw(b, 12);
	}

	/* No more renewals; "VRTX" + cookie if the subscription was ours. */
	void dropSub(bool sendStop)
	{
		std::lock_guard<std::mutex> g(subm_);
		bool was = subscribing_.exchange(false);

		if (was && sendStop && haveCookie_) {
			uint8_t b[12];
			uint64_t ck = cookie_;

			memcpy(b, "VRTX", 4);
			memcpy(b + 4, &ck, 8);
			sendRaw(b, 12);
		}
	}

	/* Half duplex image: the decision between the two streams is made under modeM_ (txBegin() takes it too). */
	int startStreaming()
	{
		std::lock_guard<std::mutex> m(modeM_);

		return startStreamingL();
	}

	int startStreamingL()
	{
		rxFail_ = 0;
		if (txOnly_) {
			SoapySDR_logf(SOAPY_SDR_ERROR,
				      "esdr: %s runs the transmit-only image: it does not receive",
				      label_.c_str());
			return -ENOTSUP;
		}
		if (hdx_ && txUse_) {
			return armStreaming();
		}
		if (tx_ && tx_->active()) {
			SoapySDR_logf(SOAPY_SDR_ERROR,
				      "esdr: %s is transmitting: the VRT link cannot receive at the same time",
				      label_.c_str());
			return -EBUSY;
		}
		txGate_ = false;
		setHold(false);
		armedPending_ = false;
		/* Subscribe: VRTS (-> VRTC), VRTS + cookie (-> VRTK, or VRTB when another host has it). */
		{
			std::lock_guard<std::mutex> g(rxm_);

			rate_ = 0;
			itemBits_ = 8;
			inForce_ = false;
			ctxHaveEpoch_ = false;
			seenGood_ = false;
		}
		subscribed_ = false;
		busy_ = false;
		subscribing_ = true;
		for (int k = 0; k < 60 && !subscribed_ && !busy_; k++) {
			if (k % 6 == 0 && !sendSub(takeover_ && haveCookie_)) {
				dropSub(false);
				SoapySDR_logf(SOAPY_SDR_ERROR, "esdr: cannot send to %s: %s", label_.c_str(),
					      strerror(sendErr_));
				return -EIO;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		if (busy_) {
			dropSub(false);
			SoapySDR_logf(SOAPY_SDR_ERROR,
				      "esdr: %s is busy: another application has the board (VRTB); add vrt_takeover=1 "
				      "to the device arguments to take it over", label_.c_str());
			return -EBUSY;
		}
		if (!subscribed_) {
			dropSub(false);
			SoapySDR_logf(SOAPY_SDR_ERROR, "esdr: %s does not accept the subscription",
				      label_.c_str());
			return -EIO;
		}
		/*
		 * The settings (up to 4 tries of an acknowledge), then the context of the epoch that was
		 * acknowledged; the wait for it starts anew after each acknowledge, and the settings are
		 * sent again if the application set others meanwhile.
		 */
		int64_t t0 = nowNs();
		bool sentOnce = false;
		int superseded = 0;

		for (;;) {
			bool valid;
			Want g, w;
			{
				std::lock_guard<std::mutex> lk(cfgm_);

				valid = goodValid_;
				g = getGoodL();
				w = getWantL();
			}
			if (!sentOnce || !valid || w != g) {
				int r = -2;
				uint64_t gen;
				{
					std::lock_guard<std::mutex> lk(cfgm_);

					gen = wantGen_;
				}
				for (int k = 0; k < 4 && r == -2; k++) {
					r = applyWant(w, 1000);
				}
				if (r == -5 && ++superseded <= 8) {
					/* 80 MS/s was refused and the application has set another rate meanwhile: send that, as the worker does */
					continue;
				}
				if (r != 0) {
					if (r == -1 || r == -3 || r == -4) {
						afterRefusal(gen);
					}
					dropSub(true);
					if (r == -3) {
						SoapySDR_logf(SOAPY_SDR_ERROR, "esdr: cannot send to %s: %s",
							      label_.c_str(), strerror(sendErr_));
					} else if (r == -4) {
						SoapySDR_logf(SOAPY_SDR_ERROR,
							      "esdr: the board reports no settings epoch: its firmware is too old");
					} else if (r == -5) {
						SoapySDR_logf(SOAPY_SDR_ERROR,
							      "esdr: the settings were changed again and again during the activation: "
							      "the stream did not start");
					} else {
						SoapySDR_logf(SOAPY_SDR_ERROR,
							      r == -1 ? "esdr: the board refused the settings (see above)"
								      : "esdr: no acknowledge of the settings from %s",
							      label_.c_str());
					}
					return -EIO;
				}
				sentOnce = true;
				t0 = nowNs();
			}
			{
				std::lock_guard<std::mutex> lk(rxm_);

				if (inForce_) {
					/* streaming_ and the last look at the want under one lock: a set made
					 * during the activation is the worker's from here on */
					std::lock_guard<std::mutex> lc(cfgm_);

					resetRun();
					lastRx_ = Clock::now();
					gone_ = false;
					streaming_ = true;
					wcv_.notify_all();
					return 0;
				}
			}
			/* after the look at inForce_ above: a run in force is no failed one; applyWant() clears an -EIO of the run before
			 * under rxm_ when the settings are acknowledged, so what is left here is the failure of the run that is in force */
			if (rxFail_.load() == -EIO) {
				/* the board says that the run of these settings does not start (onRunFailed(), above in the log) */
				dropSub(true);
				SoapySDR_logf(SOAPY_SDR_ERROR, "esdr: the board's receive run does not start (see above)");
				return -EIO;
			}
			if (nowNs() - t0 > 3000000000LL) {
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		dropSub(true);
		SoapySDR_logf(SOAPY_SDR_ERROR,
			      "esdr: the board's context does not show the settings epoch acknowledged");
		return -EIO;
	}

	/*
	 * Half duplex image: the receive stream is activated while the transmit stream of this device is active. The
	 * run holds the subscription (its VRTK, its cookie), so there is nothing to subscribe to and no settings can
	 * be sent (the board answers them "not executed" in a run): the stream is armed. It is paused like one that was
	 * running when the transmit stream began: the renewals are ours from now on, the wanted settings are sent by
	 * the worker when the board is heard in its receive mode again, and the samples count from the context that
	 * shows the epoch it acknowledged.
	 */
	int armStreaming()
	{
		{
			std::lock_guard<std::mutex> g(rxm_);

			rate_ = 0;
			itemBits_ = 8;
			inForce_ = false;
			ctxHaveEpoch_ = false;
			seenGood_ = false;
		}
		tx_->setKeepSub(true);
		subscribed_ = true;
		busy_ = false;
		subscribing_ = true;
		txGate_ = true;
		armedPending_ = true;
		rxFail_ = 0;
		setHold(false);
		std::lock_guard<std::mutex> lk(rxm_);
		std::lock_guard<std::mutex> lc(cfgm_);

		resetRun();
		lastRx_ = Clock::now();
		gone_ = false;
		streaming_ = true;
		SoapySDR_logf(SOAPY_SDR_INFO,
			      "esdr: the board transmits: the receive stream starts when the transmit stream is "
			      "deactivated (half duplex)");
		return 0;
	}

	void stopStreaming()
	{
		std::lock_guard<std::mutex> m(modeM_);

		streaming_ = false;
		armedPending_ = false;
		rxFail_ = 0;
		setHold(false);
		/* The transmit stream of this device (half duplex image) has the subscription too: a VRTX would end its run. If
		 * a session of it ended meanwhile, its VRTX is owed: setKeepSub(false) sends it. */
		const bool txOn = hdx_ && txUse_;

		if (hdx_ && tx_) {
			tx_->setKeepSub(false);
		}
		dropSub(!txOn);
		kickWorker();
	}

	/* The statistics and the sample axis of a new run (rxm_ held). */
	void resetRun()
	{
		haveBase_ = rebase_ = haveCount_ = pendingGap_ = false;
		blkN_ = 0;
		packets_ = pktsLost_ = netLossSamples_ = boardLossSamples_ = late_ = restarts_ = 0;
		bad_ = 0;
		kernelDrops_ = 0;
		/* lastKernel_ goes on across runs: the socket's count starts at 0 when it opens */
	}

	void flushBlock()
	{
		if (blkN_ == 0) {
			return;
		}
		esdr_block_hdr h{};

		h.magic = ESDR_BLOCK_MAGIC;
		h.flags = (blkGap_ ? ESDR_BLK_GAP : 0) | (blk4_ ? ESDR_BLK_4BIT : 0);
		h.samples = (uint16_t)blkN_;
		h.index = blkOut_;
		std::memcpy(blk_, &h, sizeof(h));
		blkN_ = 0;
		if (fn_) {
			fn_(blk_, ESDR_BLOCK_BYTES);
		}
	}

	void onData(const uint8_t *b, size_t len)
	{
		vrtwire::Data d;

		if (!streaming_ || !fn_ || rate_ == 0 || !inForce_) {
			return;
		}
		/* The samples are what the last context's payload format says: int8 I,Q pairs (2 bytes a sample) or 4 bit
		 * items (one byte a sample, I high nibble), carried on in blocks of the same item width (ESDR_BLK_4BIT). */
		const unsigned bits = itemBits_;
		const bool four = bits == 4U;
		const size_t bytesPer = four ? 1U : 2U;
		const size_t maxN = ESDR_BLOCK_PAYLOAD / bytesPer;

		if (bits == 0U || !vrtwire::parseData(b, len, d) || vrtwire::samplesIn(d.bodyBytes, bits) > maxN) {
			bad_++;
			return;
		}
		const uint64_t pairs = vrtwire::samplesIn(d.bodyBytes, bits);
		const uint64_t idx = vrtwire::sampleIndex(d, rate_);

		if (pairs == 0) {
			/* The board's first packet of a run has no samples (only its loss flag) and the time of the ring's
			 * start, tens of ms before the first samples that follow the radio's retune: not a sample position. */
			return;
		}
		packets_++;
		/*
		 * The time is the authority: a jump in it is counted in packets (a lost run). The count
		 * (mod 16) is only a check for losses the time does not show.
		 */
		if (haveCount_ && haveBase_ && idx == nextIn_ && ((d.count - lastCount_) & 15U) != 1U) {
			unsigned miss = (d.count - lastCount_ - 1U) & 15U;

			pktsLost_ += miss != 0 ? miss : 16U;
		}
		lastCount_ = d.count;
		haveCount_ = true;
		if (!haveBase_) {
			base_ = (int64_t)idx;
			haveBase_ = true;
			rebase_ = false;
			nextIn_ = idx;
		} else if (rebase_) {
			flushBlock();
			base_ = (int64_t)idx - (int64_t)(nextOut_ + DISCONT);
			rebase_ = false;
			pendingGap_ = true;
			restarts_++;
			nextIn_ = idx;
		} else if (idx != nextIn_) {
			if (idx > nextIn_) {
				uint64_t gap = idx - nextIn_;

				flushBlock();
				pendingGap_ = true;
				(d.loss ? boardLossSamples_ : netLossSamples_) += gap;
				pktsLost_ += (gap + pairs / 2) / pairs;
			} else if (nextIn_ - idx <= rate_ / 10U) {
				/* Behind: a repeat or reordered packet, its samples are in already. */
				late_++;
				return;
			} else {
				/* Time went back by more than a reordering: the board began again. */
				flushBlock();
				base_ = (int64_t)idx - (int64_t)(nextOut_ + DISCONT);
				pendingGap_ = true;
				restarts_++;
				nextIn_ = idx;
			}
		}
		const uint8_t *src = d.body;
		uint64_t at = idx;

		if (blkN_ != 0 && blk4_ != four) {
			flushBlock(); /* a block never mixes the two item widths */
		}
		for (uint64_t left = pairs; left > 0;) {
			if (blkN_ == 0) {
				blkOut_ = (uint64_t)((int64_t)at - base_);
				blkGap_ = pendingGap_;
				blk4_ = four;
				pendingGap_ = false;
			}
			size_t k = (size_t)std::min<uint64_t>(left, maxN - blkN_);

			std::memcpy(blk_ + sizeof(esdr_block_hdr) + bytesPer * blkN_, src, bytesPer * k);
			blkN_ += k;
			src += bytesPer * k;
			at += k;
			left -= k;
			if (blkN_ == maxN) {
				flushBlock();
			}
		}
		nextIn_ = idx + pairs;
		nextOut_ = (uint64_t)((int64_t)nextIn_ - base_);
	}

	void onContext(const uint8_t *b, size_t len)
	{
		vrtwire::Context c;

		if (!vrtwire::parseContext(b, len, c)) {
			bad_++;
			return;
		}
		if (c.state.hasFreq && c.state.freqHz >= 0.0 && c.state.freqHz < 1e11) {
			ctxFreq_ = (uint64_t)c.state.freqHz;
		}
		if (!c.state.hasRate || !(c.state.rateHz >= 1.0) || !(c.state.rateHz <= 1e9)) {
			/* not a context of this board's kind: ignored, what is in force stays */
			bad_++;
			return;
		}
		uint32_t nr = (uint32_t)std::lround(c.state.rateHz);
		/* The item width of the data that follows: 8 bit items (no field either), 4 bit ones (80 MS/s), or a layout the
		 * module does not decode (0: its data packets are counted bad). */
		const unsigned nb = c.state.hasFormat ? c.state.formatBitsPerItem : 8U;

		if (subscribing_) {
			subscribed_ = true; /* it streams to us: as good as VRTK */
		}
		if (c.state.runFailed()) {
			/* the run of these settings does not start: no data follows, this is not the run's context */
			onRunFailed(c.state, nr);
			return;
		}
		if (nb == 0U && !warnedFormat_) {
			warnedFormat_ = true;
			SoapySDR_logf(SOAPY_SDR_WARNING,
				      "esdr: the board's payload format %08x is not 8 or 4 bit complex items: its data is not decoded",
				      (unsigned)c.state.formatWord);
		}
		if (nr != rate_ || nb != itemBits_) {
			if (rate_ != 0) {
				SoapySDR_logf(SOAPY_SDR_INFO, "esdr: the board's rate is now %u S/s (%u bit items)", nr, nb);
			}
			if (rate_ != 0 && haveBase_) {
				flushBlock();
				rebase_ = true;
			}
			rate_ = nr;
			itemBits_ = nb;
		}
		ctxHaveEpoch_ = c.state.hasEpoch;
		ctxEpoch_ = c.state.epoch;
		bool gv;
		uint8_t ge;
		{
			std::lock_guard<std::mutex> g(cfgm_);

			gv = goodValid_;
			ge = goodEpoch_;
		}
		if (gv && ctxHaveEpoch_) {
			if (ctxEpoch_ == ge) {
				seenGood_ = true;
				mismatchSinceNs_ = 0;
			} else if (streaming_ && !cmdInFlight_ && mismatchSinceNs_ != 0 &&
				   nowNs() - mismatchSinceNs_ > 1500000000LL) {
				/* A safety net, whatever seenGood_ says: the settings are not those we know. */
				SoapySDR_logf(SOAPY_SDR_WARNING,
					      "esdr: the board's settings epoch is %u, not the acknowledged %u, for "
					      "over 1.5 s: sending the settings again", ctxEpoch_, ge);
				seenGood_ = false;
				mismatchSinceNs_ = 0;
				markGoodUnknown();
			} else if (mismatchSinceNs_ == 0 && !cmdInFlight_) {
				mismatchSinceNs_ = nowNs();
			}
			if (ctxEpoch_ != ge && seenGood_ && !cmdInFlight_ && streaming_) {
				/*
				 * The run we had has been replaced without a command of ours: the board
				 * restarted (its epoch is 0 again) or lost them. Its settings are not known
				 * to be ours: send them again.
				 */
				SoapySDR_logf(SOAPY_SDR_WARNING,
					      "esdr: the board's settings epoch moved from %u to %u without a "
					      "command of ours: sending the settings again", ge, ctxEpoch_);
				seenGood_ = false;
				markGoodUnknown();
			}
		}
		recomputeInForceR();
		if (inForce_ && rxFail_ == -EIO) {
			rxFail_ = 0; /* the run of the settings in force flows: the failure of an earlier one is over */
		}
	}

	/*
	 * A context of a run that does not start (Valid Data enabled and clear, vrt_cmd_context_failed() of the firmware, apps/vrt_49_2:
	 * it gave up after refused starts of the ring, and repeats the context each second until the settings, the subscriber or the
	 * mode change). Only the one of the epoch the module set counts: another is a run that has been replaced already. At 80 MS/s
	 * the board is one whose 4+4 bit mode does not work: learned like the refusal of the rate (a "no" that a re-subscription
	 * resets to what the probe said), the want goes to 40 MS/s and is sent again. At any other rate nothing can be done: the
	 * stream is in error (readStream() returns SOAPY_SDR_STREAM_ERROR, the activation fails) until the application sets
	 * something else. rxm_ held.
	 */
	void onRunFailed(const vrtwire::State &st, uint32_t nr)
	{
		bool gv;
		uint8_t ge;
		{
			std::lock_guard<std::mutex> g(cfgm_);

			gv = goodValid_;
			ge = goodEpoch_;
		}
		if (!gv || st.epoch != ge) {
			return; /* not the run of the settings we know (an older one, or ours not acknowledged yet or being sent again) */
		}
		inForce_ = false;
		seenGood_ = false;
		if (nr == RATE_4BIT && !no80_) {
			bool changed = false; /* the want was 80 MS/s: else the application has set another rate, which is what is sent */
			{
				std::lock_guard<std::mutex> g(cfgm_);

				if (wantRate_ == RATE_4BIT) {
					wantRate_ = RATES[1];
					changed = true;
				}
				no80_ = true;
				ratesGen_++;
			}
			SoapySDR_logf(SOAPY_SDR_WARNING,
				      "esdr: the board's run at 80 MS/s does not start (its context, epoch %u, says the data is not valid): its "
				      "rates are 40 MS/s and below%s", (unsigned)st.epoch, changed ? ", using 40 MS/s" : "");
			markGoodUnknown(); /* the want is sent again: the worker's next pass, the activation's next round */
			return;
		}
		if (rxFail_.exchange(-EIO) == 0) {
			SoapySDR_logf(SOAPY_SDR_ERROR,
				      "esdr: the board's receive run at %u S/s does not start (its context, epoch %u, says the data is not "
				      "valid): the stream is in error until other settings are set", nr, (unsigned)st.epoch);
		}
	}

	void onAck(const uint8_t *b, size_t len)
	{
		vrtwire::Ack a;

		if (!vrtwire::parseAck(b, len, a)) {
			bad_++;
			return;
		}
		std::lock_guard<std::mutex> g(ackm_);

		if (pendId_ == 0 || a.messageId != pendId_) {
			return;
		}
		if (a.query && !gotQ_) {
			ackQ_ = a;
			gotQ_ = true;
			ackcv_.notify_all();
		} else if (a.execution && !a.query && !gotExec_) {
			ackE_ = a;
			gotExec_ = true;
			ackcv_.notify_all();
		} else if (a.validation && !a.query && !gotV_) {
			ackV_ = a;
			gotV_ = true;
			ackcv_.notify_all();
		}
	}

	/* The board's subscription messages: "VRTC" + cookie, "VRTK", "VRTB" (data never starts 'V'). */
	void onProto(const uint8_t *b, size_t len)
	{
		if (b[3] == 'C' && len == 12) {
			uint64_t ck;

			std::memcpy(&ck, b + 4, 8);
			cookie_ = ck;
			haveCookie_ = true;
			/* The answer to a plain VRTS or a stale cookie: subscribe with the new one now. */
			if (subscribing_) {
				sendSub(takeover_ && !subscribed_);
			}
		} else if (b[3] == 'K' && subscribing_) {
			bool again = subscribed_;

			subscribed_ = true;
			busy_ = false;
			/* A new subscription while streaming: the board forgot us. Its settings are not ours. */
			if (streaming_ && again) {
				/* The board forgot us (a reboot): its settings are its defaults, and its image may be another: it
				 * is asked for 80 MS/s again when that is wanted. */
				seenGood_ = false;
				markGoodUnknown();
				recomputeInForceR();
				/* a "no" that the refusal taught (not the probe's) goes: the image may be another; the probe's verdict stays */
				const bool verdict = probeNo80_;

				if (no80_.exchange(verdict) != verdict) {
					ratesGen_++;
					SoapySDR_logf(SOAPY_SDR_INFO,
						      "esdr: the board came back: 80 MS/s is offered again (it is tried when asked for)");
				}
			}
		} else if (b[3] == 'B') {
			if (streaming_ && armedPending_ && hdx_) {
				/* armed behind a transmit stream whose activation was refused busy: there is no board for it */
				if (rxFail_.exchange(-EBUSY) == 0) {
					SoapySDR_logf(SOAPY_SDR_ERROR,
						      "esdr: busy: another application has the board (VRTB): the receive stream "
						      "cannot start");
				}
			}
			if (streaming_ && !busy_) {
				SoapySDR_logf(SOAPY_SDR_WARNING,
					      "esdr: another host has the board's stream (VRTB); not taking it back");
			}
			busy_ = true;
		}
	}

	void handle(const uint8_t *b, size_t len)
	{
		VrtTx *t = txFwd_.load();
		const bool txOn = t != nullptr && t->forwarding();
		const char tk = txp_kind(b, len);

		if (txOn && !hdx_) {
			/* the transmit image: all of the board's datagrams are the stream's */
			t->onDatagram(rxNow_, b, len);
			return;
		}
		if (t == nullptr && (tk == 'O' || tk == 'A')) {
			/* the probe of the transmit side, before there is a VrtTx */
			(tk == 'O' ? txpoSeen_ : txakSeen_) = true;
			return;
		}
		if (tk != 0) {
			/* a TXAK, TXST or TXPO: the transmit stream's (half duplex image: only while it is active) */
			if (txOn) {
				t->onDatagram(rxNow_, b, len);
			}
			return;
		}
		if (len >= 4 && std::memcmp(b, "VRT", 3) == 0) {
			onProto(b, len);
			if (txOn) {
				/* the run's subscription messages too: VRTB is a refusal, VRTC the cookie */
				t->onDatagram(rxNow_, b, len);
			}
			return;
		}
		const vrtwire::Kind kind = vrtwire::classify(b, len);

		if ((kind == vrtwire::Kind::Data || kind == vrtwire::Kind::Context) && txGate_ && !gateOpens()) {
			return; /* the receive stream is paused: the board sends no samples that count now */
		}
		switch (kind) {
		case vrtwire::Kind::Data:
			alive_ = true;
			armedPending_ = false;
			onData(b, len);
			break;
		case vrtwire::Kind::Context:
			alive_ = true;
			armedPending_ = false;
			onContext(b, len);
			break;
		case vrtwire::Kind::Ack:
			onAck(b, len);
			break;
		default:
			bad_++;
		}
	}

	/*
	 * A data or context packet arrives while the gate is closed (rxm_ held). While a transmit session is under way
	 * it is the board's last of the receive mode, not to be taken; with none, the board is heard receiving again
	 * (after the run, or between two bursts): the stream resumes.
	 */
	bool gateOpens()
	{
		if (txLive_) {
			return false;
		}
		txGate_ = false;
		lastRx_ = Clock::now();
		{
			std::lock_guard<std::mutex> g(cfgm_);

			/* the settings asked for in the pause are not the ones this run has: no samples before the board has taken them */
			holdUntilGood_ = getWantL() != getGoodL();
		}
		if (haveBase_) {
			/* The board's receive mode began again, whatever time the transmit run took: a discontinuity
			 * the reader is told of (END_BURST), and the sample axis goes on from where it was. */
			flushBlock();
			rebase_ = true;
		}
		recomputeInForceR();
		SoapySDR_logf(SOAPY_SDR_INFO, "esdr: the receive stream resumes (the board receives again)");
		kickWorker();
		return true;
	}

	void rxLoop()
	{
		constexpr int BATCH = 64;
		constexpr size_t PKT = 2048;
		std::vector<uint8_t> bufs((size_t)BATCH * PKT);
		std::vector<std::array<char, 64>> ctrl(BATCH);
		mmsghdr m[BATCH];
		iovec iov[BATCH];
		auto lastRenew = Clock::now();

		for (int k = 0; k < BATCH; k++) {
			iov[k].iov_base = &bufs[(size_t)k * PKT];
			iov[k].iov_len = PKT;
		}
		while (!stop_) {
			for (int k = 0; k < BATCH; k++) {
				std::memset(&m[k].msg_hdr, 0, sizeof(m[k].msg_hdr));
				m[k].msg_hdr.msg_iov = &iov[k];
				m[k].msg_hdr.msg_iovlen = 1;
				m[k].msg_hdr.msg_control = ctrl[k].data();
				m[k].msg_hdr.msg_controllen = ctrl[k].size();
			}
			int n = recvmmsg(fd_, m, BATCH, MSG_WAITFORONE, nullptr);
			auto now = Clock::now();

			rxNow_ = nowNs();

			if (n < 0) {
				n = 0;
				if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR &&
				    errno != ECONNREFUSED) {
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
			}
			{
				std::lock_guard<std::mutex> g(rxm_);

				for (int k = 0; k < n; k++) {
					for (cmsghdr *c = CMSG_FIRSTHDR(&m[k].msg_hdr); c != nullptr;
					     c = CMSG_NXTHDR(&m[k].msg_hdr, c)) {
						if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SO_RXQ_OVFL) {
							uint32_t d;

							std::memcpy(&d, CMSG_DATA(c), 4);
							/* a count since the socket opened: its rise is what was lost */
							kernelDrops_ += (uint32_t)(d - lastKernel_);
							lastKernel_ = d;
						}
					}
					if ((m[k].msg_hdr.msg_flags & MSG_TRUNC) != 0) {
						bad_++;
						continue;
					}
					handle(&bufs[(size_t)k * PKT], m[k].msg_len);
				}
				if (n > 0) {
					/* A batch is what came together: no sample waits for a block to fill. */
					flushBlock();
				}
				/* Life is data or context: a VRTB or VRTC is not a stream. */
				if (alive_) {
					alive_ = false;
					lastRx_ = now;
					busy_ = false;
					if (gone_.exchange(false)) {
						SoapySDR_logf(SOAPY_SDR_INFO, "esdr: the board answers again");
						if (streaming_) {
							/* It may have rebooted meanwhile: its settings are not known. */
							rebase_ = haveBase_;
							seenGood_ = false;
							markGoodUnknown();
							recomputeInForceR();
						}
					}
				} else if (streaming_ && !gone_ && !txLive_ &&
					   std::chrono::duration<double>(now - std::max(lastRx_, Clock::time_point(std::chrono::nanoseconds(
										 txQuietNs_.load())))).count() > SILENT_S) {
					gone_ = true;
					linkLost_++;
					SoapySDR_logf(SOAPY_SDR_WARNING,
						      "esdr: nothing from %s for %.0f s: link lost (renewals go on)",
						      label_.c_str(), SILENT_S);
				}
			}
			if (subscribing_ && now - lastRenew >= std::chrono::milliseconds(250)) {
				lastRenew = now;
				sendSub();
			}
		}
	}

	std::string label_;
	sockaddr_storage peer_{};
	socklen_t peerLen_ = 0;
	bool txOnly_ = false; /* the board only transmits: the transmit-only image */
	bool hdx_ = false;    /* the board receives and transmits, one at a time: apps/vrt_49_2 */
	std::atomic<bool> txpoSeen_{false}; /* a TXPO arrived (the receive thread sets it) */
	std::atomic<bool> txakSeen_{false}; /* a TXAK arrived (the same, in the probe: before there is a VrtTx) */
	/* Half duplex: the transmit stream of this device is active, or its run has ended and the board has not been
	 * heard in the receive mode yet. The receive stream is paused: its data is not taken, no settings are sent. */
	std::atomic<bool> txGate_{false};
	/* Half duplex: the transmit stream of this device is activating or active (txBegin() to txEnd(), by the device). */
	std::atomic<bool> txUse_{false};
	/* Half duplex: a transmit session is under way (VrtTx::attachGate()): the board does not receive, silence is no loss. */
	std::atomic<bool> txLive_{false};
	std::atomic<int64_t> txQuietNs_{0}; /* the last session's end (or the stream's): the silence counts from here */
	std::mutex modeM_; /* the half duplex decisions: txBegin(), startStreaming(), stopStreaming() */
	std::atomic<bool> armedPending_{false}; /* the receive stream was armed behind a transmit stream and has not been heard yet */
	std::atomic<int> rxFail_{0};            /* its failure, said by readStream(): -EBUSY (armed behind a refused transmit), -EIO (a run that does not start) */
	bool holdUntilGood_ = false;            /* cfgm_: after a pause, no samples until the board has the settings asked for */
	std::unique_ptr<VrtTx> tx_;
	std::atomic<VrtTx *> txFwd_{nullptr};
	int64_t rxNow_ = 0; /* the receive thread's clock for the batch it handles */
	int fd_ = -1, rcvbuf_ = 0;
	std::thread thread_;
	std::atomic<bool> stop_{false};
	std::atomic<bool> streaming_{false}, gone_{false};

	/* The settings: want and good (see the comment at Want) under cfgm_; one command at a time (cmdm_). */
	std::mutex cfgm_, cmdm_, ackm_;
	std::condition_variable wcv_;
	uint64_t wantFreq_ = 2412000000ULL;
	uint32_t wantRate_ = 20000000;
	int wantGain_ = -1;
	uint64_t goodFreq_ = 2412000000ULL;
	uint32_t goodRate_ = 20000000;
	int goodGain_ = -1;
	uint8_t goodEpoch_ = 0;
	bool goodValid_ = false;
	uint64_t wantGen_ = 0, doneGen_ = 0, refusedGen_ = ~0ULL;
	bool stopW_ = false;
	std::thread worker_;
	std::atomic<bool> cmdInFlight_{false};
	const bool takeover_;
	std::atomic<bool> subscribing_{false}, subscribed_{false}, busy_{false}, haveCookie_{false};
	std::atomic<uint64_t> cookie_{0};
	std::mutex subm_;
	std::atomic<uint32_t> msgId_{0};
	std::atomic<int> sendErr_{0};
	std::condition_variable ackcv_;
	uint32_t pendId_ = 0;
	bool gotExec_ = false, gotQ_ = false, gotV_ = false;
	vrtwire::Ack ackE_, ackQ_, ackV_;
	std::atomic<int64_t> lastCmdNs_{0};
	/* 80 MS/s is not among the rates the board offers: until it has said it takes it (discover80() at open: a dry run before the
	 * subscription), and again once it refuses it (applyWant); ratesGen_ counts the changes of the list after the open. */
	std::atomic<bool> no80_{true};
	std::atomic<bool> probeNo80_{true}; /* what the probe at open said (no80_ at that time): the re-subscription goes back to it */
	std::atomic<unsigned> ratesGen_{0};

	/* The receive thread's state, under rxm_ (which startRx, stopRx and SET_MODE take too). */
	std::mutex rxm_;
	RxFn fn_;
	Clock::time_point lastRx_{};
	uint32_t rate_ = 0;
	/* Bits per item of the data packets in force, from the last context's payload format: 8 (int8 I,Q pairs, also a
	 * context without the field), 4 (one byte per sample), 0 (a layout this module does not decode: no data). */
	unsigned itemBits_ = 8;
	bool warnedFormat_ = false;
	bool alive_ = false;
	/* good is valid and the last context carries its epoch: samples count (rxm_, set by recomputeInForceR()). */
	bool inForce_ = false;
	bool ctxHaveEpoch_ = false, seenGood_ = false;
	int64_t mismatchSinceNs_ = 0;
	uint8_t ctxEpoch_ = 0;
	bool haveBase_ = false, rebase_ = false, haveCount_ = false, pendingGap_ = false;
	unsigned lastCount_ = 0;
	int64_t base_ = 0;
	uint64_t nextIn_ = 0, nextOut_ = 0, blkOut_ = 0;
	bool blkGap_ = false, blk4_ = false;
	size_t blkN_ = 0;
	uint8_t blk_[ESDR_BLOCK_BYTES];
	uint32_t lastKernel_ = 0;

	/* Counters of the run (read by the sensors without a lock: they are only for show). */
	std::atomic<uint64_t> packets_{0}, pktsLost_{0}, netLossSamples_{0}, boardLossSamples_{0},
		kernelDrops_{0}, late_{0}, restarts_{0}, bad_{0}, linkLost_{0}, ctxFreq_{0};
};

/* The board is in use by another application (VRTB, TXAK busy or not the subscriber): activateStream() returns -EBUSY. */
struct EsdrBusy : std::runtime_error {
	using std::runtime_error::runtime_error;
};

class SoapyEsdr : public SoapySDR::Device {
public:
	explicit SoapyEsdr(const SoapySDR::Kwargs &args)
	{
		if (args.count("vrt")) {
			auto vl = std::make_unique<VrtLink>(args.at("vrt"), args.count("vrt_port")
								  ? args.at("vrt_port") : "",
							  args.count("vrt_takeover") && args.at("vrt_takeover") != "0");
			vrtLink_ = vl.get();
			link_ = std::move(vl);
			/* int8 items to the reader; the wire has 4 bit items at 80 MS/s (one byte a sample, I in the high nibble,
			 * unpacked in onBlock()). Transmit only to the transmit-only image. */
			narrow_ = true;
			vrt_ = true;
			nibbleIHigh_ = true;
			vrtLink_->tx().configure(parseTxArgs(args));
			txRateHz_ = 20e6;
			txFreqHz_ = 2437e6;
		} else if (args.count("port")) {
			link_ = std::make_unique<SerialLink>(
				args.at("port"),
				args.count("baud") ? std::stoul(args.at("baud")) : 0UL);
			/* About 500 kB/s each way: 250 kS/s fits as 8-bit items only. */
			narrow_ = true;
		} else if (args.count("badge")) {
			link_ = std::make_unique<FramedLink>(
				args.at("badge"),
				args.count("baud") ? std::stoul(args.at("baud")) : 5000000UL,
				!args.count("fast") || args.at("fast") != "0");
			narrow_ = true;
		} else {
			link_ = std::make_unique<UsbLink>(args.count("serial") ? args.at("serial") : "");
		}
		struct esdr_info info{};

		if (link_->ctrlIn(ESDR_REQ_GET_INFO, &info, sizeof(info)) == (int)sizeof(info) &&
		    info.magic == ESDR_INFO_MAGIC) {
			freqMinHz_ = (double)info.freq_min_hz;
			freqMaxHz_ = (double)info.freq_max_hz;
			rateMaxHz_ = (double)info.rx_rate_max_hz;
			rateSteps_ = info.rx_rate_count;
			rxGainMax_ = info.rx_gain_max;
			txGainMax_ = info.tx_gain_max;
		}
		/* max >> k, or what the device lists between them (ESDR_CAP_RATE_LIST). */
		for (unsigned k = 0; k < rateSteps_; k++) {
			rates_.push_back(rateMaxHz_ / (double)(1u << k));
		}
		if ((info.caps & ESDR_CAP_RATE_LIST) != 0U) {
			uint32_t list[ESDR_RATES_MAX];
			int got = link_->ctrlIn(ESDR_REQ_GET_RATES, list, sizeof(list));

			if (got >= 4) {
				rates_.assign(list, list + got / 4);
			}
		}
		if (rates_.empty()) {
			rates_.push_back(rateMaxHz_);
		}
		if (vrt_) {
			ratesSeen_ = vrtLink_->ratesGen(); /* the list above is the link's now */
		}
		/* Start from what the device runs with. */
		struct esdr_state st{};

		if (link_->ctrlIn(ESDR_REQ_GET_STATE, &st, sizeof(st)) >=
		    (int)ESDR_STATE_MIN_SIZE) {
			freqHz_ = (double)st.freq_hz;
			rateHz_ = (double)st.sample_rate_hz;
			bwHz_ = (double)st.bandwidth_hz;
			rxAuto_ = st.rx_gain == ESDR_GAIN_AUTO;
			rxGain_ = rxAuto_ ? 0 : st.rx_gain;
			txGain_ = st.tx_gain;
			corrPpm_ = st.freq_corr_ppb / 1000.0;
		}
	}

	/* The device arguments of the VRT link's transmit stream (documented in apps/osmosdr/soapy/README.rst). */
	static TxConfig parseTxArgs(const SoapySDR::Kwargs &args)
	{
		TxConfig c;
		auto num = [&](const char *key, double lo, double hi, double dflt) {
			if (!args.count(key)) {
				return dflt;
			}
			char *e = nullptr;
			double v = std::strtod(args.at(key).c_str(), &e);

			if (e == args.at(key).c_str() || *e != '\0' || !(v >= lo && v <= hi)) {
				throw std::runtime_error(std::string("esdr: ") + key + "=" + args.at(key) +
							 ": a number from " + std::to_string((long)lo) + " to " +
							 std::to_string((long)hi) + " is expected");
			}
			return v;
		};

		c.maxAmp = (int)num("tx_max_amp", 1, 127, 4);
		c.allowAmp = num("tx_allow_amp", 0, 1, 0) != 0;
		c.rt = num("tx_rt", 0, 1, 0) != 0;
		c.rf = num("tx_rf", 0, 1, 0) != 0;
		c.armWaitS = num("tx_arm_wait", 0, 3600, 60);
		c.maxMbps = (uint32_t)num("tx_max_mbps", 1, 100000, TXP_MAX_MBPS);
		c.ringMs = num("tx_ring_ms", 2, 1000, 50);
		c.spinUs = (int)num("tx_spin_us", 0, 1000, 30);
		c.dport = (uint16_t)num("vrt_dport", 1, 65535, 4994);
		if (args.count("tx_fmt")) {
			const std::string &f = args.at("tx_fmt");

			if (f != "iq8" && f != "w32") {
				throw std::runtime_error("esdr: tx_fmt=" + f + ": iq8 or w32 is expected");
			}
			c.w32 = f == "w32";
		}
		return c;
	}

	~SoapyEsdr() override
	{
		if (rxRunning_) {
			stopRx();
		}
		if (txRunning()) {
			stopTx();
		}
	}

	/* ---- identification ---- */
	std::string getDriverKey(void) const override { return "esdr"; }
	std::string getHardwareKey(void) const override
	{
		if (vrt_) {
			return vrtLink_->hdx() ? "ESP-SDR vrt_49_2 (half duplex VITA 49.2 over UDP)"
			       : vrtLink_->txOnly() ? "ESP-SDR transmit-only (DAC stream over UDP)"
						    : "ESP-SDR receive-only (VITA 49.2 over UDP)";
		}
		return "ESP-SDR osmosdr";
	}

	SoapySDR::Kwargs getHardwareInfo(void) const override
	{
		SoapySDR::Kwargs info;

		info["serial"] = link_->serial();
		return info;
	}

	/* ---- channels ---- */
	/* A device with no transmit gain does not transmit. */
	size_t getNumChannels(const int direction) const override
	{
		if (vrt_) {
			/* the transmit image (the transmit-only image) only transmits, the receive-only image only receives, the half
			 * duplex image (apps/vrt_49_2) does both, one at a time */
			return vrtLink_->hdx() || (direction == SOAPY_SDR_TX) == vrtLink_->txOnly() ? 1 : 0;
		}
		return direction == SOAPY_SDR_TX && txGainMax_ == 0 ? 0 : 1;
	}
	bool getFullDuplex(const int, const size_t) const override { return false; }

	/* ---- streaming ---- */
	std::vector<std::string> getStreamFormats(const int, const size_t) const override
	{
		return {SOAPY_SDR_CS8, SOAPY_SDR_CS16, SOAPY_SDR_CF32};
	}

	std::string getNativeStreamFormat(const int, const size_t, double &fullScale) const override
	{
		fullScale = narrow_ ? 127 : 32767;
		return narrow_ ? SOAPY_SDR_CS8 : SOAPY_SDR_CS16;
	}

	SoapySDR::Stream *setupStream(const int direction, const std::string &format,
				      const std::vector<size_t> &channels,
				      const SoapySDR::Kwargs &args) override
	{
		if (!channels.empty() && (channels.size() != 1 || channels[0] != 0)) {
			throw std::runtime_error("esdr: one channel only");
		}
		if (format != SOAPY_SDR_CS8 && format != SOAPY_SDR_CS16 && format != SOAPY_SDR_CF32) {
			throw std::runtime_error("esdr: format must be CS8, CS16 or CF32");
		}
		/* CF32 travels as 16-bit items, or 8-bit ones on the serial link. */
		int floatBits = narrow_ ? 8 : 16;

		if (direction == SOAPY_SDR_TX) {
			if (vrt_ && !vrtLink_->txOnly() && !vrtLink_->hdx()) {
				throw std::runtime_error("esdr: this board runs the receive-only image: it receives only "
							 "(the image that transmits is apps/vrt_49_2)");
			}
			txKind_ = format == SOAPY_SDR_CS8 ? TxIn::I8 : format == SOAPY_SDR_CS16 ? TxIn::I16
												   : TxIn::F32;
			txFloat_ = format == SOAPY_SDR_CF32;
			txBits_ = format == SOAPY_SDR_CS8 ? 8 : format == SOAPY_SDR_CS16 ? 16 : floatBits;
			return reinterpret_cast<SoapySDR::Stream *>(&txTag_);
		}
		float_ = format == SOAPY_SDR_CF32;
		cs16_ = format == SOAPY_SDR_CS16;
		bits_ = format == SOAPY_SDR_CS8 ? 8 : format == SOAPY_SDR_CS16 ? 16 : floatBits;
		/* bits=4: 4-bit items on the wire where the device offers them (half the bytes of
		 * 8-bit ones: twice the rate a USB full-speed link carries), unpacked to CS8. */
		want4_ = args.count("bits") && args.at("bits") == "4";
		trigRatio_ = args.count("trigger") ? std::stod(args.at("trigger")) : 0.0;
		trigPost_ = args.count("post") ? (uint32_t)std::stoul(args.at("post"))
					       : ESDR_TRIG_SAMPLES / 2U;
		return reinterpret_cast<SoapySDR::Stream *>(&rxTag_);
	}

	void closeStream(SoapySDR::Stream *stream) override
	{
		deactivateStream(stream, 0, 0);
	}

	size_t getStreamMTU(SoapySDR::Stream *) const override { return 4096; }

	/* The receive stream's arguments (gr-soapy refuses any not listed). */
	SoapySDR::ArgInfoList getStreamArgsInfo(const int direction, const size_t) const override
	{
		SoapySDR::ArgInfoList list;

		if (direction != SOAPY_SDR_RX || vrt_) {
			return list;
		}

		SoapySDR::ArgInfo bits, trigger, post;

		bits.key = "bits";
		bits.name = "Wire bits";
		bits.description = "4: 4-bit items on the wire where the device offers them";
		bits.type = SoapySDR::ArgInfo::STRING;
		bits.value = "";
		list.push_back(bits);
		trigger.key = "trigger";
		trigger.name = "Trigger ratio";
		trigger.description = "Triggered 80 MS/s snapshots of bursts this many times the "
				      "quiet power (a radio with the trigger mode); 0: a stream";
		trigger.type = SoapySDR::ArgInfo::FLOAT;
		trigger.value = "0";
		list.push_back(trigger);
		post.key = "post";
		post.name = "Samples after the trigger";
		post.type = SoapySDR::ArgInfo::INT;
		post.value = std::to_string(ESDR_TRIG_SAMPLES / 2U);
		list.push_back(post);
		return list;
	}

	/*
	 * Half duplex: starting one direction stops the other. GNU Radio calls this from a block's
	 * start(): a throw there ends the block's thread before the scheduler's start barrier, and
	 * top_block::start() never returns, which is a frozen gqrx. So a refusal is an error code.
	 */
	int activateStream(SoapySDR::Stream *stream, const int, const long long, const size_t) override
	{
		try {
			if (isTx(stream)) {
				if (rxRunning_) {
					if (vrt_ && !vrtLink_->hdx()) {
						throw std::runtime_error("esdr: the VRT link cannot transmit while it receives: "
									 "deactivate the receive stream first");
					}
					/* the half duplex image: the receive stream of this device pauses (VrtLink::txBegin()) */
					if (!vrt_) {
						stopRx();
					}
				}
				startTx();
			} else {
				if (txRunning()) {
					if (vrt_ && !vrtLink_->hdx()) {
						throw std::runtime_error("esdr: the VRT link cannot receive while it transmits: "
									 "deactivate the transmit stream first");
					}
					/* the half duplex image: the receive stream starts when the transmit stream ends */
					if (!vrt_) {
						stopTx();
					}
				}
				startRx();
			}
		} catch (const EsdrBusy &e) {
			SoapySDR_logf(SOAPY_SDR_ERROR, "%s", e.what());
			return -EBUSY;
		} catch (const std::exception &e) {
			SoapySDR_logf(SOAPY_SDR_ERROR, "%s", e.what());
			return SOAPY_SDR_STREAM_ERROR;
		}
		return 0;
	}

	int deactivateStream(SoapySDR::Stream *stream, const int, const long long) override
	{
		if (isTx(stream)) {
			if (vrt_ && txActivating_) {
				/* an activation is under way (another thread): it is abandoned, wherever it is, also before it has
				 * made the stream active (a request that start() has not seen finds the stream active below) */
				vrtLink_->tx().requestAbort();
			}
			if (txRunning() || (vrt_ && vrtLink_->tx().active())) {
				stopTx();
			}
		} else if (rxRunning_) {
			stopRx();
		}
		return 0;
	}

	/*
	 * Blocking write: the device holds the data back while its backlog is
	 * full, which paces the caller to the sample rate.
	 */
	int writeStream(SoapySDR::Stream *, const void *const *buffs, const size_t numElems,
			int &flags, const long long, const long timeoutUs) override
	{
		if (vrt_) {
			/* HAS_TIME is ignored: the samples are played in order as soon as the board has them */
			if (!txRunning()) {
				flags = 0;
				return SOAPY_SDR_STREAM_ERROR;
			}
			return vrtLink_->tx().write(buffs[0], numElems, flags, timeoutUs);
		}
		size_t item = txBits_ == 16 ? 4 : 2;
		size_t n = std::min(numElems, txBuf_.size() / item);
		uint8_t *o = txBuf_.data();
		int done = 0;

		flags = 0;
		if (!txRunning()) {
			return SOAPY_SDR_STREAM_ERROR;
		}
		if (txFloat_) {
			const float *in = reinterpret_cast<const float *>(buffs[0]);

			for (size_t k = 0; k < 2 * n; k++) {
				float v = std::max(-1.0f, std::min(1.0f, in[k]));

				if (txBits_ == 16) {
					int16_t q = (int16_t)std::lrint(v * 32767.0f);

					o[2 * k] = (uint8_t)q;
					o[2 * k + 1] = (uint8_t)(q >> 8);
				} else {
					o[k] = (uint8_t)(int8_t)std::lrint(v * 127.0f);
				}
			}
		} else {
			std::memcpy(o, buffs[0], n * item);
		}
		done = link_->writeSamples(o, n * item, timeoutUs);
		if (done < 0) {
			return SOAPY_SDR_STREAM_ERROR;
		}
		if (done == 0) {
			return SOAPY_SDR_TIMEOUT;
		}
		return done / (int)item;
	}

	/* The transmit stream's events (VRT link): UNDERFLOW, TIME_ERROR, END_BURST when a burst has ended. */
	int readStreamStatus(SoapySDR::Stream *stream, size_t &chanMask, int &flags, long long &timeNs,
			     const long timeoutUs) override
	{
		if (!vrt_ || !isTx(stream) || !txRunning()) {
			return SOAPY_SDR_NOT_SUPPORTED;
		}
		chanMask = 1;
		timeNs = 0;
		return vrtLink_->tx().readStatus(flags, timeoutUs);
	}

	int readStream(SoapySDR::Stream *, void *const *buffs, const size_t numElems,
		       int &flags, long long &timeNs, const long timeoutUs) override
	{
		bool overflow = false;
		size_t n;

		if (vrt_ && vrtLink_->rxFailure() != 0) {
			/* armed behind a transmit stream that was refused busy: there is no board for this stream (the log says why) */
			flags = 0;
			timeNs = 0;
			return SOAPY_SDR_STREAM_ERROR;
		}
		if (float_) {
			size_t want = std::min(numElems, conv_.size() / 2);
			float *out = reinterpret_cast<float *>(buffs[0]);

			n = ring_.pop(reinterpret_cast<uint8_t *>(conv_.data()), want, (int)timeoutUs,
				      overflow);
			if (bits_ == 8) {
				const int8_t *c = reinterpret_cast<const int8_t *>(conv_.data());

				for (size_t k = 0; k < 2 * n; k++) {
					out[k] = (float)c[k] * (1.0f / 128.0f);
				}
			} else {
				for (size_t k = 0; k < 2 * n; k++) {
					out[k] = (float)conv_[k] * (1.0f / 32768.0f);
				}
			}
		} else if (cs16_ && bits_ == 8) {
			size_t want = std::min(numElems, conv_.size() / 2);
			int16_t *out = reinterpret_cast<int16_t *>(buffs[0]);

			n = ring_.pop(reinterpret_cast<uint8_t *>(conv_.data()), want, (int)timeoutUs,
				      overflow);

			const int8_t *c = reinterpret_cast<const int8_t *>(conv_.data());

			for (size_t k = 0; k < 2 * n; k++) {
				out[k] = (int16_t)(c[k] * 256);
			}
		} else {
			n = ring_.pop(reinterpret_cast<uint8_t *>(buffs[0]), numElems, (int)timeoutUs,
				      overflow);
		}

		flags = 0;
		timeNs = 0;
		if (n == 0) {
			return SOAPY_SDR_TIMEOUT;
		}
		if (overflow) {
			flags |= SOAPY_SDR_END_BURST;
		}
		return (int)n;
	}

	/* ---- gains, frequency, rate, bandwidth: forwarded to the device ---- */
	std::vector<std::string> listGains(const int direction, const size_t) const override
	{
		if (direction == SOAPY_SDR_RX) {
			return {"RF"};
		}
		return {"TX"};
	}

	bool hasGainMode(const int direction, const size_t) const override
	{
		return direction == SOAPY_SDR_RX;
	}

	void setGainMode(const int direction, const size_t, const bool automatic) override
	{
		if (direction != SOAPY_SDR_RX) {
			return;
		}
		if (link_->ctrlOut(ESDR_REQ_SET_RX_GAIN, automatic ? ESDR_GAIN_AUTO : (uint16_t)rxGain_,
				   nullptr, 0) < 0 && vrt_) {
			SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: gain mode refused");
			return;
		}
		rxAuto_ = automatic;
	}

	/*
	 * The VRT link's settings are the link's: it rolls them back on a refusal, also one that comes
	 * later and when the want was adopted from the board. The cache follows (every path).
	 */
	void syncFromLink() const
	{
		auto *self = const_cast<SoapyEsdr *>(this);
		struct esdr_state st{};

		refreshRates();
		if (vrt_ && link_->ctrlIn(ESDR_REQ_GET_STATE, &st, sizeof(st)) >= (int)ESDR_STATE_MIN_SIZE) {
			self->freqHz_ = (double)st.freq_hz;
			self->rateHz_ = (double)st.sample_rate_hz;
			self->rxAuto_ = st.rx_gain == ESDR_GAIN_AUTO;
			if (!self->rxAuto_) {
				self->rxGain_ = st.rx_gain; /* in automatic mode the manual value stays */
			}
		}
	}

	/* The VRT link's rate list changes once: it loses 80 MS/s when the board refuses it (VrtLink::applyWant). */
	void refreshRates() const
	{
		if (!vrt_) {
			return;
		}
		std::lock_guard<std::mutex> g(ratesM_);
		const unsigned gen = vrtLink_->ratesGen();

		if (gen == ratesSeen_) {
			return;
		}
		uint32_t list[ESDR_RATES_MAX];
		int got = link_->ctrlIn(ESDR_REQ_GET_RATES, list, sizeof(list));
		auto *self = const_cast<SoapyEsdr *>(this);

		self->ratesSeen_ = gen;
		if (got >= 4) {
			self->rates_.assign(list, list + got / 4);
			self->rateMaxHz_ = self->rates_[0];
		}
	}

	bool getGainMode(const int direction, const size_t) const override
	{
		syncFromLink();
		return direction == SOAPY_SDR_RX && rxAuto_;
	}

	void setGain(const int direction, const size_t channel, const double value) override
	{
		setGain(direction, channel, direction == SOAPY_SDR_RX ? "RF" : "TX", value);
	}

	void setGain(const int direction, const size_t, const std::string &, const double value) override
	{
		if (direction == SOAPY_SDR_RX) {
			int g = (int)std::max(0.0, std::min((double)rxGainMax_, value));

			if (link_->ctrlOut(ESDR_REQ_SET_RX_GAIN, (uint16_t)g, nullptr, 0) < 0 && vrt_) {
				SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: gain %d refused", g);
				return;
			}
			rxAuto_ = false;
			rxGain_ = g;
		} else if (vrt_) {
			if (!txGainLogged_) {
				txGainLogged_ = true;
				SoapySDR_logf(SOAPY_SDR_INFO,
					      "esdr: the transmit gain is not set over the network: the amplitude is the "
					      "scale of the samples (CS8: iq8 counts, 127 is full scale, tx_max_amp %d)",
					      vrtLink_->tx().config().maxAmp);
			}
		} else {
			txGain_ = (int)std::max(0.0, std::min((double)txGainMax_, value));
			link_->ctrlOut(ESDR_REQ_SET_TX_GAIN, (uint16_t)txGain_, nullptr, 0);
		}
	}

	double getGain(const int direction, const size_t) const override
	{
		syncFromLink();
		return direction == SOAPY_SDR_RX ? (double)rxGain_ : (double)txGain_;
	}

	double getGain(const int direction, const size_t channel, const std::string &) const override
	{
		return getGain(direction, channel);
	}

	/* PHY gain table indices and TX power steps, not dB. */
	SoapySDR::Range getGainRange(const int direction, const size_t) const override
	{
		return SoapySDR::Range(0, direction == SOAPY_SDR_RX ? rxGainMax_ : txGainMax_, 1);
	}

	SoapySDR::Range getGainRange(const int direction, const size_t channel,
				     const std::string &) const override
	{
		return getGainRange(direction, channel);
	}

	/* One LO: a direction's frequency goes to the device while that direction runs. */
	void setFrequency(const int direction, const size_t, const double frequency,
			  const SoapySDR::Kwargs &) override
	{
		if (direction == SOAPY_SDR_TX) {
			txFreqHz_ = frequency;
			if (vrt_) {
				if (!txFreqLogged_) {
					txFreqLogged_ = true;
					SoapySDR_logf(SOAPY_SDR_INFO,
						      "esdr: the transmit frequency is set on the board's UART (`tx init "
						      "<MHz>`), there is no network retune yet: %.3f MHz is noted and must "
						      "match the board", frequency / 1e6);
				}
				return;
			}
			if (txRunning()) {
				setFreq((uint64_t)frequency);
			}
			return;
		}
		/* On the VRT link the settings are the link's, which keeps them while a transmit run pauses the receive stream
		 * (the half duplex image); on a USB radio the TX mode is the radio's and the cache is all there is. */
		if ((vrt_ || !txRunning()) && setFreq((uint64_t)frequency) < 0 && vrt_) {
			/* The VRT link refuses what the board refuses: the old frequency stays. */
			SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: %.0f Hz refused, staying at %.0f Hz", frequency,
				      freqHz_);
			return;
		}
		freqHz_ = frequency;
	}

	double getFrequency(const int direction, const size_t) const override
	{
		syncFromLink();
		return direction == SOAPY_SDR_TX ? txFreqHz_ : freqHz_;
	}

	SoapySDR::RangeList getFrequencyRange(const int direction, const size_t) const override
	{
		if (vrt_ && direction == SOAPY_SDR_TX) {
			/* where the board allows RF (txs_rf_ok: 2400 to 2483.5 MHz less the tone and a guard) */
			return {SoapySDR::Range(2400e6, 2483.5e6)};
		}
		return {SoapySDR::Range(freqMinHz_, freqMaxHz_)};
	}

	/*
	 * The device takes the nearest of its rates: report that one, or the
	 * application reads at a different rate than the samples arrive.
	 */
	void setSampleRate(const int direction, const size_t, const double rate) override
	{
		if (vrt_) {
			/* What the link wants and offers now: after a fallback it runs 40 MS/s and has no 80 (the worker may have
			 * done that since the last call), so the rounding below and the cache are the link's */
			syncFromLink();
		}
		double actual = direction == SOAPY_SDR_TX && vrt_ ? vrtTxRate(rate) : deviceRate(rate);

		if (actual != rate) {
			SoapySDR_logf(SOAPY_SDR_INFO, "esdr: %.0f S/s requested, %.0f S/s used", rate,
				      actual);
		}
		if (direction == SOAPY_SDR_TX) {
			if (vrt_ && txRunning() && actual != txRateHz_) {
				SoapySDR_logf(SOAPY_SDR_WARNING,
					      "esdr: the transmit rate cannot change while the stream runs, staying at "
					      "%.0f S/s", txRateHz_);
				return;
			}
			txRateHz_ = actual;
			if (vrt_) {
				return;
			}
			if (txRunning()) {
				setU32(ESDR_REQ_SET_SAMPLE_RATE, (uint32_t)actual);
			}
			return;
		}
		double before = rateHz_;

		if ((vrt_ || !txRunning()) && setU32(ESDR_REQ_SET_SAMPLE_RATE, (uint32_t)actual) < 0 && vrt_) {
			SoapySDR_logf(SOAPY_SDR_WARNING, "esdr: %.0f S/s refused, staying at %.0f S/s", actual,
				      before);
			return;
		}
		if (vrt_) {
			/* A board image without 80 MS/s refuses it: the link learned that and runs the next rate down (when it
			 * is streaming; else the want is kept and the activation finds out): what it wants now is the rate. */
			syncFromLink();
			if (rateHz_ != actual) {
				SoapySDR_logf(SOAPY_SDR_INFO, "esdr: %.0f S/s is not a rate of this board, using %.0f S/s", actual,
					      rateHz_);
				actual = rateHz_;
			}
		}
		rateHz_ = actual;
		/*
		 * The backlog is in time: a faster stream needs more room. Snapshots have no rate,
		 * and a reader tells them apart only by counting: a reset would cut one.
		 */
		if (rxRunning_ && trigRatio_ <= 0 && actual != before) {
			/*
			 * On the VRT link the board's restart for the new rate can reach the ring (and
			 * flag its discontinuity) before this reset, while the command waits for its
			 * acknowledge: the flag must survive it.
			 */
			ring_.reset(bits_ == 16 ? 4 : 2, rateHz_);
			if (vrt_) {
				/* The board's restart for the new rate is a discontinuity: always said. */
				ring_.flagLoss();
			}
		}
	}

	/* The transmit stream's rates (the transmit-only image): 20 and 40 MS/s. */
	static double vrtTxRate(double rate) { return rate * rate >= 20e6 * 40e6 ? 40e6 : 20e6; }

	/* The device's rate nearest to @p rate on a log scale (its own rounding, esdr_dev.h). */
	double deviceRate(double rate) const
	{
		std::lock_guard<std::mutex> g(ratesM_);

		for (size_t k = 0; k + 1 < rates_.size(); k++) {
			if (rate * rate >= rates_[k] * rates_[k + 1]) {
				return rates_[k];
			}
		}
		return rates_.back();
	}

	double getSampleRate(const int direction, const size_t) const override
	{
		syncFromLink();
		return direction == SOAPY_SDR_TX ? txRateHz_ : rateHz_;
	}

	std::vector<double> listSampleRates(const int direction, const size_t) const override
	{
		if (vrt_ && direction == SOAPY_SDR_TX) {
			return {20e6, 40e6};
		}
		refreshRates();
		std::lock_guard<std::mutex> g(ratesM_);

		return rates_;
	}

	/* The rates themselves, slowest first: nothing between them is taken as asked. */
	SoapySDR::RangeList getSampleRateRange(const int direction, const size_t) const override
	{
		SoapySDR::RangeList ranges;

		if (vrt_ && direction == SOAPY_SDR_TX) {
			return {SoapySDR::Range(20e6, 20e6), SoapySDR::Range(40e6, 40e6)};
		}
		refreshRates();
		std::lock_guard<std::mutex> g(ratesM_);

		for (auto r = rates_.rbegin(); r != rates_.rend(); ++r) {
			ranges.push_back(SoapySDR::Range(*r, *r));
		}
		return ranges;
	}

	void setBandwidth(const int, const size_t, const double bw) override
	{
		if (vrt_) {
			return; /* the board picks its bandwidth: nothing to cache that it refuses */
		}
		bwHz_ = bw;
		setU32(ESDR_REQ_SET_BANDWIDTH, (uint32_t)bw);
	}

	double getBandwidth(const int, const size_t) const override { return bwHz_; }

	bool hasFrequencyCorrection(const int direction, const size_t) const override
	{
		return direction == SOAPY_SDR_RX && !vrt_;
	}

	void setFrequencyCorrection(const int direction, const size_t, const double value) override
	{
		if (direction != SOAPY_SDR_RX || vrt_) {
			return;
		}
		corrPpm_ = value;
		setU32(ESDR_REQ_SET_FREQ_CORR, (uint32_t)(int32_t)(value * 1000.0));
	}

	double getFrequencyCorrection(const int, const size_t) const override { return corrPpm_; }

	/* Sensors: the radio chip's die temperature and its own crystal calibration (the
	 * library's, under the correction above), where the device has them. */
	std::vector<std::string> listSensors(void) const override
	{
		std::vector<std::string> keys = {"corr_ppb", "lo_residual_hz"};
		uint8_t b[2];

		/* The classic ESP32 has no sensor: asking for what is not listed fails. */
		if (link_->ctrlIn(ESDR_REQ_GET_TEMP, b, sizeof(b)) == (int)sizeof(b)) {
			keys.insert(keys.begin(), "temperature");
		}
		if (vrt_) {
			/* The board's crystal calibration is not on the Ethernet link. */
			keys = link_->sensorKeys();
		}
		return keys;
	}

	SoapySDR::ArgInfo getSensorInfo(const std::string &key) const override
	{
		SoapySDR::ArgInfo info;

		info.key = key;
		if (key.compare(0, 4, "vrt_") == 0) {
			info.name = "VRT link: " + key.substr(4);
			info.type = SoapySDR::ArgInfo::INT;
		} else if (key == "temperature") {
			info.name = "Die temperature";
			info.units = "C";
			info.type = SoapySDR::ArgInfo::FLOAT;
		} else if (key == "corr_ppb") {
			info.name = "Crystal correction in force on the device";
			info.units = "ppb";
			info.type = SoapySDR::ArgInfo::INT;
		} else if (key == "lo_residual_hz") {
			info.name = "LO offset the device's correction leaves";
			info.units = "Hz";
			info.type = SoapySDR::ArgInfo::INT;
		}
		return info;
	}

	std::string readSensor(const std::string &key) const override
	{
		std::string v;

		if (link_->readSensor(key, v)) {
			return v;
		}
		if (key == "temperature") {
			uint8_t b[2];
			char t[16];

			if (link_->ctrlIn(ESDR_REQ_GET_TEMP, b, sizeof(b)) != (int)sizeof(b)) {
				throw std::runtime_error("esdr: no temperature sensor");
			}
			snprintf(t, sizeof(t), "%.1f", (int16_t)(b[0] | b[1] << 8) / 10.0);
			return t;
		}
		struct esdr_cal c{};

		if (link_->ctrlIn(ESDR_REQ_GET_CAL, &c, sizeof(c)) != (int)sizeof(c)) {
			throw std::runtime_error("esdr: no crystal calibration on this device");
		}
		if (key == "corr_ppb") {
			return std::to_string(c.corr_ppb);
		}
		if (key == "lo_residual_hz") {
			return std::to_string(c.lo_residual_hz);
		}
		throw std::runtime_error("esdr: unknown sensor " + key);
	}

private:
	int setU32(uint8_t req, uint32_t v)
	{
		uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};

		return link_->ctrlOut(req, 0, b, 4);
	}

	int setFreq(uint64_t hz)
	{
		uint8_t b[8];

		for (int i = 0; i < 8; i++) {
			b[i] = (uint8_t)(hz >> (8 * i));
		}
		return link_->ctrlOut(ESDR_REQ_SET_FREQ, 0, b, 8);
	}

	bool isTx(SoapySDR::Stream *stream) const
	{
		return reinterpret_cast<const char *>(stream) == &txTag_;
	}

	/* The transmit stream runs: on the VRT link when its start() has returned and no stop() has begun (VrtTx owns that). */
	bool txRunning() const { return vrt_ ? vrtLink_->tx().running() : txUsbRunning_.load(); }

	void startTx()
	{
		if (vrt_) {
			std::string err;
			VrtTx &t = vrtLink_->tx();

			/* a deactivateStream() from another thread while this runs abandons it (VrtTx::requestAbort()) */
			t.clearAbort();
			txActivating_ = true;
			vrtLink_->txBegin(); /* half duplex image: the receive stream of this device pauses */
			int r = t.start((uint32_t)std::lround(txRateHz_ / 1e6), txKind_, err);

			txActivating_ = false;
			if (r < 0) {
				vrtLink_->txEnd();
				if (r == -EBUSY) {
					throw EsdrBusy(err);
				}
				throw std::runtime_error(err);
			}
			return;
		}
		link_->ctrlOut(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, nullptr, 0);
		setFreq((uint64_t)txFreqHz_);
		setU32(ESDR_REQ_SET_SAMPLE_RATE, (uint32_t)txRateHz_);
		link_->ctrlOut(ESDR_REQ_SET_TX_GAIN, (uint16_t)txGain_, nullptr, 0);
		link_->ctrlOut(ESDR_REQ_SET_FORMAT, (uint16_t)txBits_, nullptr, 0);
		if (link_->ctrlOut(ESDR_REQ_SET_MODE, ESDR_MODE_TX, nullptr, 0) < 0) {
			throw std::runtime_error("esdr: the radio does not transmit");
		}
		txUsbRunning_ = true;
	}

	void stopTx()
	{
		if (vrt_) {
			vrtLink_->tx().stop(); /* the stream is not running any more when this returns */
			vrtLink_->txEnd();
			return;
		}
		link_->ctrlOut(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, nullptr, 0);
		txUsbRunning_ = false;
	}

	void startRx()
	{
		syncFromLink(); /* what the link wants, not what a refusal left in the cache */
		if (float_ || cs16_) {
			/* CF32 and CS16 travel as 16-bit items up to 250 kS/s, else as 8-bit ones
			 * widened here: the C6 offers 16 bit only up to there, and USB full speed
			 * carries 500 kS/s of 8-bit items, not of 16-bit ones. */
			bits_ = narrow_ || rateHz_ > 250000 ? 8 : 16;
		}
		if (trigRatio_ > 0) {
			/* Snapshots are 8-bit items whatever the format. */
			bits_ = 8;
		}
		wire4_ = want4_ && bits_ == 8 && trigRatio_ <= 0;

		size_t itemBytes = bits_ == 16 ? 4 : 2;

		ring_.reset(itemBytes, rateHz_);
		expect_ = 0;
		haveExpect_ = false;
		synced_ = false;
		carryLen_ = 0;
		rxSamples_ = gaps_ = gapZeros_ = gapSkipped_ = resyncs_ = snaps_ = 0;
		link_->ctrlOut(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, nullptr, 0);
		setFreq((uint64_t)freqHz_);
		if (trigRatio_ > 0) {
			uint8_t le[4] = {(uint8_t)trigPost_, (uint8_t)(trigPost_ >> 8),
					 (uint8_t)(trigPost_ >> 16), (uint8_t)(trigPost_ >> 24)};

			link_->ctrlOut(ESDR_REQ_SET_RX_GAIN,
				       rxAuto_ ? ESDR_GAIN_AUTO : (uint16_t)rxGain_, nullptr, 0);
			if (link_->ctrlOut(ESDR_REQ_SET_TRIGGER, (uint16_t)std::lrint(trigRatio_ * 16),
					   le, 4) < 0 ||
			    link_->ctrlOut(ESDR_REQ_SET_MODE, ESDR_MODE_TRIGGER, nullptr, 0) < 0) {
				throw std::runtime_error("esdr: the radio has no trigger mode");
			}
			rxRunning_ = true;
			link_->startRx([this](const uint8_t *p, size_t n) { onBytes(p, n); });
			return;
		}
		setU32(ESDR_REQ_SET_SAMPLE_RATE, (uint32_t)rateHz_);
		if (bwHz_ > 0) {
			setU32(ESDR_REQ_SET_BANDWIDTH, (uint32_t)bwHz_);
		}
		link_->ctrlOut(ESDR_REQ_SET_RX_GAIN, rxAuto_ ? ESDR_GAIN_AUTO : (uint16_t)rxGain_,
			nullptr, 0);
		link_->ctrlOut(ESDR_REQ_SET_FORMAT, (uint16_t)(wire4_ ? 4 : bits_), nullptr, 0);
		const int started = link_->ctrlOut(ESDR_REQ_SET_MODE, ESDR_MODE_RX, nullptr, 0);

		if (vrt_ && started == -EBUSY) {
			/* another application has the board (VRTB): the link has said why in the log */
			throw EsdrBusy("esdr: busy: another application has the board; deactivate the other stream "
				       "there, or add vrt_takeover=1 to take it over");
		}
		if (started < 0) {
			if (vrt_) {
				/* A refusal rolled the link's settings back: ours must tell what is asked now. */
				struct esdr_state st{};

				if (link_->ctrlIn(ESDR_REQ_GET_STATE, &st, sizeof(st)) >= (int)ESDR_STATE_MIN_SIZE) {
					freqHz_ = (double)st.freq_hz;
					rateHz_ = (double)st.sample_rate_hz;
					rxAuto_ = st.rx_gain == ESDR_GAIN_AUTO;
					if (!rxAuto_) {
						rxGain_ = st.rx_gain;
					}
				}
			}
			throw std::runtime_error(vrt_ ? "esdr: the board does not start the stream (see the log above)"
						      : "esdr: the radio refuses to receive (osmosdr on the S31 needs "
							"a high-speed USB link)");
		}
		if (vrt_) {
			/* The board may have refused 80 MS/s at this activation: the link runs the next rate down (applyWant). */
			const double asked = rateHz_;

			syncFromLink();
			if (rateHz_ != asked) {
				SoapySDR_logf(SOAPY_SDR_INFO, "esdr: the board runs %.0f S/s, not the %.0f S/s asked for", rateHz_, asked);
				ring_.reset(itemBytes, rateHz_);
			}
		}

		rxRunning_ = true;
		link_->startRx([this](const uint8_t *p, size_t n) { onBytes(p, n); });
	}

	void stopRx()
	{
		/* The device first: with no transfers queued it would only fill and overflow. */
		link_->ctrlOut(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, nullptr, 0);
		link_->stopRx();
		rxRunning_ = false;
		SoapySDR_logf(SOAPY_SDR_INFO,
			      "esdr: rx stopped: %llu samples, %llu snapshots, %llu gaps (%llu zero "
			      "filled, %llu skipped), %llu dropped by a slow reader, %llu resync steps",
			      (unsigned long long)rxSamples_, (unsigned long long)snaps_,
			      (unsigned long long)gaps_, (unsigned long long)gapZeros_,
			      (unsigned long long)gapSkipped_, (unsigned long long)ring_.dropped(),
			      (unsigned long long)resyncs_);
		std::string line = link_->statusLine();

		if (!line.empty()) {
			SoapySDR_logf(SOAPY_SDR_INFO, "esdr: %s", line.c_str());
		}
	}

	/*
	 * The receive stream is split into whole EBLK blocks (the device never
	 * splits one across transfers) and converted into the ring. A gap in the
	 * device's sample index is filled with zeros, bounded, so GRC/gqrx see a
	 * continuous time axis instead of a jump. A longer one, which would push out
	 * what the ring holds, is counted and reported as SOAPY_SDR_END_BURST.
	 */
	/* A plausible header of a block kind this module decodes. */
	static bool headerOk(const uint8_t *p)
	{
		return esdr_block_hdr_ok(p, ESDR_BLK_GAP | ESDR_BLK_OVERFLOW | ESDR_BLK_16BIT |
					    ESDR_BLK_TEST | ESDR_BLK_4BIT | ESDR_BLK_TRIGGER);
	}

	void onBlock(const uint8_t *p)
	{
		struct esdr_block_hdr h{};

		std::memcpy(&h, p, sizeof(h));
		if ((h.flags & ESDR_BLK_TRIGGER) != 0U) {
			/* Snapshots back to back: no zeros between them. */
			snaps_ += (h.flags & ESDR_BLK_GAP) != 0U;
			ring_.push(p + sizeof(h), h.samples);
			rxSamples_ += h.samples;
			return;
		}
		if (haveExpect_ && h.index > expect_) {
			uint64_t missing = h.index - expect_;

			gaps_++;
			if (missing < 1000000U) {
				/* Missing samples become zeros: the time axis stays continuous. */
				static const uint8_t zeros[4 * 1024] = {0};
				size_t item = bits_ == 16 ? 4 : 2;

				for (uint64_t z = missing; z > 0;) {
					uint64_t k = std::min<uint64_t>(z, sizeof(zeros) / item);

					ring_.push(zeros, (size_t)k);
					z -= k;
				}
				gapZeros_ += missing;
			} else {
				gapSkipped_ += missing;
				ring_.flagLoss();
			}
		}
		if ((h.flags & ESDR_BLK_4BIT) != 0U) {
			/* Each nibble sign extended, times 16: CS8 items. The order of the nibbles in a byte: the USB link has the
			 * first item (I) in the low nibble; the VRT link (VITA 49.2 link efficient packing, first item in the MSBs)
			 * has it in the high one. */
			uint8_t wide[2 * ESDR_BLOCK_PAYLOAD];
			const uint8_t *src = p + sizeof(h);

			if (nibbleIHigh_) {
				for (unsigned int k = 0; k < h.samples; k++) {
					wide[2 * k] = (uint8_t)(src[k] & 0xf0);
					wide[2 * k + 1] = (uint8_t)(src[k] << 4);
				}
			} else {
				for (unsigned int k = 0; k < h.samples; k++) {
					wide[2 * k] = (uint8_t)(src[k] << 4);
					wide[2 * k + 1] = (uint8_t)(src[k] & 0xf0);
				}
			}
			ring_.push(wide, h.samples);
		} else {
			ring_.push(p + sizeof(h), h.samples);
		}
		rxSamples_ += h.samples;
		expect_ = h.index + h.samples;
		haveExpect_ = true;
	}

	/*
	 * Bulk data into whole blocks. Alignment is lost when an earlier session
	 * stopped mid-block; it is found again on the device's 64-byte packets.
	 */
	void onBytes(const uint8_t *p, size_t n)
	{
		while (n > 0) {
			if (!synced_) {
				if (n < 64) {
					return;
				}
				if (headerOk(p)) {
					synced_ = true;
					carryLen_ = 0;
					continue;
				}
				p += 64;
				n -= 64;
				resyncs_++;
				continue;
			}
			if (carryLen_ > 0 || n < ESDR_BLOCK_BYTES) {
				size_t k = std::min(ESDR_BLOCK_BYTES - carryLen_, n);

				std::memcpy(carry_ + carryLen_, p, k);
				carryLen_ += k;
				p += k;
				n -= k;
				if (carryLen_ < ESDR_BLOCK_BYTES) {
					return;
				}
				carryLen_ = 0;
				if (!headerOk(carry_)) {
					synced_ = false;
					continue;
				}
				onBlock(carry_);
				continue;
			}
			if (!headerOk(p)) {
				synced_ = false;
				continue;
			}
			onBlock(p);
			p += ESDR_BLOCK_BYTES;
			n -= ESDR_BLOCK_BYTES;
		}
	}

	std::unique_ptr<Link> link_;
	VrtLink *vrtLink_ = nullptr; /* link_ when it is the VRT link */
	TxIn txKind_ = TxIn::I8;
	bool txGainLogged_ = false, txFreqLogged_ = false;

	double freqMinHz_ = 100e6, freqMaxHz_ = 6000e6, rateMaxHz_ = 250e3;
	unsigned rateSteps_ = 5;
	/* The device's receive rates, fastest first (filled when it opens). */
	std::vector<double> rates_;
	unsigned ratesSeen_ = 0; /* the VRT link's rate list generation rates_ was read at */
	mutable std::mutex ratesM_; /* rates_ and ratesSeen_: the getters of several threads refresh them */
	unsigned rxGainMax_ = 82, txGainMax_ = 17;

	double freqHz_ = 100e6, rateHz_ = 250e3, bwHz_ = 0, corrPpm_ = 0;
	int rxGain_ = 0, txGain_ = 0;
	bool rxAuto_ = true;
	/* Serial link: CF32 and the native format travel as 8-bit items. */
	bool narrow_ = false;
	/* The VRT link: the board's Ethernet stream. */
	bool vrt_ = false;
	int bits_ = 16;
	bool want4_ = false, wire4_ = false;
	/* The nibble order of 4 bit blocks: I in the high nibble (VRT link) or in the low one (USB link). */
	bool nibbleIHigh_ = false;
	/* trigger=<ratio>: triggered snapshots (0: a stream), post=<samples> after the trigger. */
	double trigRatio_ = 0;
	uint32_t trigPost_ = ESDR_TRIG_SAMPLES / 2U;
	uint64_t snaps_ = 0;
	bool float_ = false, cs16_ = false;
	/* Stream handles: addresses of these tags. */
	char rxTag_ = 0, txTag_ = 0;
	/* Transmit: own frequency and rate (the device has one of each, set at activation). */
	double txFreqHz_ = 2450e6, txRateHz_ = 250e3;
	int txBits_ = 16;
	bool txFloat_ = false;
	/* read by the stream calls of other threads (a deactivation while the activation waits) */
	std::atomic<bool> txUsbRunning_{false}; /* the USB and serial links; the VRT link's is VrtTx::running() */
	std::atomic<bool> txActivating_{false}; /* an activation of the VRT transmit stream is under way */
	std::vector<uint8_t> txBuf_ = std::vector<uint8_t>(16 * ESDR_BLOCK_BYTES);
	/* CF32 staging: CS16 items popped from the ring. */
	std::vector<int16_t> conv_ = std::vector<int16_t>(2 * 65536);

	std::atomic<bool> rxRunning_{false};
	/* Receive parser state and counters (the link's receive thread). */
	uint64_t rxSamples_ = 0, gaps_ = 0, gapZeros_ = 0, gapSkipped_ = 0, resyncs_ = 0;
	uint64_t expect_ = 0;
	bool haveExpect_ = false, synced_ = false;
	uint8_t carry_[ESDR_BLOCK_BYTES];
	size_t carryLen_ = 0;
	SampleRing ring_;
};

static SoapySDR::KwargsList findEsdr(const SoapySDR::Kwargs &args)
{
	SoapySDR::KwargsList result;
	libusb_context *ctx;

	/* The board's Ethernet stream is named, not found: nothing is sent here. */
	if (args.count("vrt")) {
		SoapySDR::Kwargs dev;

		dev["driver"] = "esdr";
		dev["vrt"] = args.at("vrt");
		for (const char *k : {"vrt_port", "vrt_takeover", "vrt_dport", "tx_max_amp", "tx_allow_amp", "tx_rf",
				      "tx_arm_wait", "tx_max_mbps", "tx_ring_ms", "tx_spin_us", "tx_fmt", "tx_rt"}) {
			if (args.count(k)) {
				dev[k] = args.at(k);
			}
		}
		dev["label"] = "ESP-SDR VITA 49.2 over UDP (" + args.at("vrt") + ")";
		result.push_back(dev);
		return result;
	}
	if (libusb_init(&ctx) != 0) {
		return result;
	}
	libusb_device **list;
	ssize_t n = libusb_get_device_list(ctx, &list);

	for (ssize_t i = 0; i < n; i++) {
		libusb_device_descriptor dd;
		libusb_device_handle *h;
		char sn[64] = "";

		if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != ESDR_VID ||
		    dd.idProduct != ESDR_PID) {
			continue;
		}
		if (libusb_open(list[i], &h) == 0) {
			if (dd.iSerialNumber != 0) {
				libusb_get_string_descriptor_ascii(h, dd.iSerialNumber,
								   (unsigned char *)sn, sizeof(sn));
			}
			libusb_close(h);
		}
		if (args.count("serial") && args.at("serial") != sn) {
			continue;
		}
		SoapySDR::Kwargs dev;

		dev["driver"] = "esdr";
		dev["serial"] = sn;
		dev["label"] = std::string("ESP-SDR osmosdr (") + sn + ")";
		result.push_back(dev);
	}
	libusb_free_device_list(list, 1);
	/* The MCH2022 badge with apps/mch2022_coproc on its RP2040. */
	std::string badge;

	if (!args.count("port") &&
	    openCoproc(ctx, args.count("badge") ? args.at("badge") : "", nullptr, &badge)) {
		SoapySDR::Kwargs dev;

		dev["driver"] = "esdr";
		dev["badge"] = badge;
		dev["label"] = "ESP-SDR osmosdr_serial, MCH2022 badge (" + badge + ")";
		result.push_back(dev);
	}
	libusb_exit(ctx);
	/* The serial link (osmosdr (serial variant)) is not probed: name its port. */
	if (args.count("port")) {
		SoapySDR::Kwargs dev;

		dev["driver"] = "esdr";
		dev["port"] = args.at("port");
		dev["label"] = "ESP-SDR osmosdr_serial (" + args.at("port") + ")";
		result.push_back(dev);
	}
	return result;
}

static SoapySDR::Device *makeEsdr(const SoapySDR::Kwargs &args)
{
	return new SoapyEsdr(args);
}

static SoapySDR::Registry registerEsdr("esdr", &findEsdr, &makeEsdr, SOAPY_SDR_ABI_VERSION);
