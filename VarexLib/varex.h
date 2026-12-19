#pragma once

#include "server.h"
#include "Acq.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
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
		uint64_t target_gen;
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
		void restart_acquisition();
		void log_health();
		void increment_buffer_index();

		void set_streaming_target(const std::string& ip, const std::string& port);
		void set_reconnect_per_frame(bool enable);
		void start_sender_thread();
		void stop_sender_thread();

		AcquisitionState get_status();
		uint32_t get_exposure_time();
		int get_gain();

		int64_t next_frame_seq();
		uint64_t current_acq_gen() const;
		int64_t resolve_frame_train_id(int64_t current_train_id);
		uint16_t resolve_buffer_slot(UINT act_ret, DWORD dwSecFrame);

	private:
		friend void CALLBACK frame_callback(HACQDESC detector_handle);
		int64_t resolve_frame_train_id_locked(int64_t current_train_id);
		void enqueue_frame(FrameJob job, int64_t raw_tid, int64_t arrival_ms, UINT slot_result);
		void start_locked();
		bool stop_locked();
		void discard_queue_locked();
		void sender_loop();
		bool ensure_connected(const std::string& address, const std::string& port, StreamDeadline deadline);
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
		bool reconnect_requested_ = false;
		std::atomic<uint64_t> target_generation_;
		// All job storage is allocated at startup. No allocator in the callback.
		std::array<FrameJob, BUFFERSPERDET> frame_queue_{};
		size_t head_ = 0, queued_ = 0;
		std::array<int64_t, BUFFERSPERDET> slot_sequence_{};
		uint64_t dropped_overruns_;
		uint64_t discarded_ = 0;
		bool stop_sender_;
		std::thread sender_thread_;

		std::atomic<int64_t> frame_count_;
		std::atomic<int64_t> started_ms_{0}, callback_ms_{0}, sent_ms_{0};
		std::atomic<uint64_t> sent_{0}, failed_{0}, connections_{0}, ready_errors_{0}, metadata_errors_{0};
		std::atomic<UINT> last_ready_error_{0};
		std::atomic<int64_t> last_raw_tid_{0}, last_assigned_tid_{0};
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
