#pragma once

#include "server.h"
#include "Acq.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#define STDGAIN 4

typedef UINT16 PixelT;

#define BUFALIGNMENT 4096
#define BUFFERSPERDET 50

#define PIXELSPERFRAME(detdescp) ((((UINT64)((detdescp)->rows)) * ((UINT64)((detdescp)->columns))))
#define BYTESPERFRAME(detdescp) (PIXELSPERFRAME(detdescp) * sizeof(PixelT))

#define PIXELSPERBUFFER(detdescp) (PIXELSPERFRAME(detdescp) * ((detdescp)->buff_frames))
#define BYTESPERBUFFER(detdescp) (PIXELSPERBUFFER(detdescp) * sizeof(PixelT))

namespace varex {
	enum class AcquisitionState {
		Idle = 0,
		Collecting,
	};

	enum class TriggerMode {
		Internal = 0,
		External
	};

	struct FrameJob {
		uint16_t buf_ind;
		int64_t train_id;
		int64_t frame_seq;
		uint64_t acq_gen;
		uint16_t hw_frame_cnt;
		uint16_t real_int_ms;
		uint16_t real_int_us;
		DWORD act_frame;
		DWORD sec_frame;
	};

	struct Detector {
		HACQDESC handle;
		UINT id;
		PixelT* acqbuffP;
		PixelT* send_bufP;
		PixelT* liveframeP;
		UINT16 buff_frames;
		std::atomic<uint16_t> buff_ind;
		WORD gain;
		UINT16 rows, columns;
		HANDLE acqEndEvent;

		Detector();
		~Detector();

		// Non-copyable, non-movable: XISL holds a raw pointer to `this` via Acquisition_SetAcqData
		Detector(const Detector&) = delete;
		Detector& operator=(const Detector&) = delete;
		Detector(Detector&&) = delete;
		Detector& operator=(Detector&&) = delete;

		void set_exposure_time(uint32_t milli_seconds);
		void set_gain(uint32_t new_gain);
		void enable_internal_trigger();
		void enable_external_trigger();
		TriggerMode get_trigger_mode();
		void start_acquisition();
		void stop_acquisition();
		void increment_buffer_index();

		void set_streaming_target(const std::string& ip, const std::string& port);
		void set_reconnect_per_frame(bool enable);
		void start_sender_thread();
		void stop_sender_thread();

		// Called from XISL frame_callback (must return quickly without blocking I/O)
		void enqueue_frame(const FrameJob& job);

		AcquisitionState get_status();
		uint32_t get_exposure_time();
		int get_gain();

		int64_t next_frame_seq();
		uint64_t current_acq_gen() const;
		int64_t resolve_frame_train_id(int64_t current_train_id);
		uint16_t resolve_buffer_slot(UINT act_ret, DWORD dwSecFrame);

	private:
		void sender_loop();
		bool ensure_connected(const std::string& address, const std::string& port);
		void close_streaming_socket();
		bool transmit_frame(const FrameJob& job, const char* pixel_ptr, const std::string& address, const std::string& port, bool reconnect_each_frame);

		std::mutex control_mutex_;
		uint32_t exposure_time; // in ms
		AcquisitionState state;
		TriggerMode trigger_mode;

		// Owned exclusively by sender_thread_ once started
		SOCKET streaming_socket;

		// Asynchronous frame queue & streaming config (guarded by queue_mutex_)
		std::mutex queue_mutex_;
		std::condition_variable queue_cv_;
		std::string streaming_address;
		std::string streaming_port;
		bool reconnect_per_frame_;
		uint64_t target_generation_;
		std::deque<FrameJob> frame_queue_;
		uint64_t dropped_overruns_;
		bool stop_sender_;
		std::thread sender_thread_;

		std::atomic<int64_t> frame_count_;
		std::atomic<uint64_t> acq_generation_;
		std::atomic<DWORD> last_sec_frame_;
		std::atomic<bool> sec_frame_unreliable_;
		int64_t last_frame_train_id_; // guarded by queue_mutex_
	};

	std::vector<std::unique_ptr<Detector>> get_detectors(bool reconnect_per_frame = false);
	unsigned int get_detector_num();
	void get_next_varex(ACQDESCPOS* desc_pos, const int index, Detector& detector);

	void CALLBACK frame_callback(HACQDESC detector_handle);

	class VarexException : public std::runtime_error {
	public:
		explicit VarexException(const char* msg) : std::runtime_error(msg) {}
	};

	long enable_logging();
}
