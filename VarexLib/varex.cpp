#include "varex.h"
#include "train_info.h"
#include <plog/Log.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <ios>
#include <malloc.h>

namespace {
	// Fast strided 64-bit FNV-1a hash over a frame buffer (~32k samples on 2880x2880, <20 us).
	// Used in sender_loop() to detect stale/duplicate ring-buffer reads at runtime.
	uint64_t fast_frame_hash(const varex::PixelT* pixels, uint64_t total_pixels) {
		uint64_t h = 14695981039346656037ULL;
		if (pixels == nullptr || total_pixels == 0) {
			return h;
		}
		constexpr uint64_t kStride = 257; // prime stride hits all rows & columns
		for (uint64_t i = 0; i < total_pixels; i += kStride) {
			uint16_t v = pixels[i];
			h ^= static_cast<uint64_t>(v & 0xFFU);
			h *= 1099511628211ULL;
			h ^= static_cast<uint64_t>((v >> 8) & 0xFFU);
			h *= 1099511628211ULL;
		}
		return h;
	}
}

namespace varex {

	std::vector<std::unique_ptr<Detector>> get_detectors(bool reconnect_per_frame) {
		PLOGI << "Initializing detectors...";
		unsigned int num_detectors = get_detector_num();
		PLOGI << "Found " << num_detectors << " detectors.";

		std::vector<std::unique_ptr<Detector>> detectors;
		detectors.reserve(num_detectors);
		ACQDESCPOS desc_pos = 0;

		for (unsigned int i = 0; i < num_detectors; i++) {
			std::unique_ptr<Detector> detector(new Detector());
			detector->set_reconnect_per_frame(reconnect_per_frame);
			get_next_varex(&desc_pos, static_cast<int>(i), *detector);
			detector->start_sender_thread();
			detector->enable_external_trigger();
			detector->set_exposure_time(100);
			detector->start_acquisition();
			detectors.push_back(std::move(detector));
		}
		return detectors;
	}

	unsigned int get_detector_num() {
		unsigned int uiNumSensors = 0;
		Acquisition_EnumSensors(&uiNumSensors, true, false);
		return uiNumSensors;
	}

	void get_next_varex(ACQDESCPOS* desc_pos, const int index, Detector& detector)
	{
		HACQDESC detector_handle = NULL;
		CHwHeaderInfo header_info;
		CHwHeaderInfoEx header_info_ex;
		if (Acquisition_GetNextSensor(desc_pos, &detector_handle) != HIS_ALL_OK) {
			throw VarexException("Error accessing sensor.");
		}
		detector.id = static_cast<UINT>(index);
		detector.handle = detector_handle;
		Acquisition_GetHwHeaderInfoEx(detector_handle, &header_info, &header_info_ex);

		int channel = 0;
		UINT channel_type = 0;
		if (Acquisition_GetCommChannel(detector_handle, &channel_type, &channel)) {
			throw VarexException("Failed to request communication channel for sensor.");
		}

		// detector info parameters:
		UINT frames = 0, rows = 0, columns = 0, data_type = 0, sort_flags = 0;
		BOOL irq_enabled = FALSE;
		DWORD acq_type = 0, system_id = 0, sync_mode = 0, access = 0;

		// initialize the detector
		Acquisition_Abort(detector_handle);
		Acquisition_SetCameraMode(detector_handle, 0);
		Acquisition_SetCameraGain(detector_handle, STDGAIN);

		if (Acquisition_GetConfiguration(detector_handle,
			&frames, &rows, &columns, &data_type, &sort_flags, &irq_enabled,
			&acq_type, &system_id, &sync_mode, &access) != HIS_ALL_OK) {
			throw VarexException("Error requesting configuration of sensor.");
		}

		detector.rows = static_cast<UINT16>(rows);
		detector.columns = static_cast<UINT16>(columns);
		detector.buff_frames = BUFFERSPERDET;
		detector.acqbuffP = static_cast<PixelT*>(_aligned_malloc(BYTESPERBUFFER(&detector), BUFALIGNMENT));
		detector.send_bufP = static_cast<PixelT*>(_aligned_malloc(BYTESPERFRAME(&detector), BUFALIGNMENT));
		if (detector.acqbuffP != nullptr && detector.send_bufP != nullptr) {
			std::memset(detector.acqbuffP, 0, BYTESPERBUFFER(&detector));
			std::memset(detector.send_bufP, 0, BYTESPERFRAME(&detector));
		}
		else {
			throw VarexException("Unable to allocate acquisition buffer memory.");
		}

		// Register stable heap address of Detector (never copied/moved)
		Acquisition_SetAcqData(detector.handle, &detector);

		if (Acquisition_DefineDestBuffers(detector.handle, detector.acqbuffP,
			detector.buff_frames, detector.rows, detector.columns) != HIS_ALL_OK) {
			throw VarexException("Error defining destination buffers.");
		}

		Acquisition_ResetFrameCnt(detector.handle);

		if (Acquisition_SetCallbacksAndMessages(detector.handle, NULL, 0, 0,
			frame_callback, NULL) != HIS_ALL_OK) {
			throw VarexException("Error while defining frame callback for detector.");
		}
	}

	Detector::Detector()
		: handle(NULL),
		  id(0),
		  acqbuffP(nullptr),
		  send_bufP(nullptr),
		  liveframeP(nullptr),
		  buff_frames(0),
		  buff_ind(0),
		  gain(STDGAIN),
		  rows(0),
		  columns(0),
		  acqEndEvent(NULL),
		  exposure_time(12),
		  state(AcquisitionState::Idle),
		  trigger_mode(TriggerMode::Internal),
		  streaming_socket(INVALID_SOCKET),
		  streaming_address(""),
		  streaming_port(""),
		  reconnect_per_frame_(false),
		  target_generation_(0),
		  dropped_overruns_(0),
		  stop_sender_(false),
		  frame_count_(0),
		  acq_generation_(0),
		  last_sec_frame_(0),
		  sec_frame_unreliable_(false),
		  last_frame_train_id_(0)
	{
	}

	Detector::~Detector() {
		if (handle != NULL) {
			Acquisition_Abort(handle);
			Acquisition_SetCallbacksAndMessages(handle, NULL, 0, 0, NULL, NULL);
			Acquisition_SetAcqData(handle, nullptr);
		}
		stop_sender_thread();
		close_streaming_socket();
		if (handle != NULL) {
			Acquisition_Close(handle);
			handle = NULL;
		}
		if (send_bufP != nullptr) {
			_aligned_free(send_bufP);
			send_bufP = nullptr;
		}
		if (acqbuffP != nullptr) {
			_aligned_free(acqbuffP);
			acqbuffP = nullptr;
		}
		if (liveframeP != nullptr) {
			_aligned_free(liveframeP);
			liveframeP = nullptr;
		}
	}

	AcquisitionState Detector::get_status() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		return state;
	}

	void Detector::set_exposure_time(uint32_t milli_seconds) {
		std::lock_guard<std::mutex> lock(control_mutex_);
		if (milli_seconds > 4294967U) {
			PLOGW << "Exposure time " << milli_seconds << " ms exceeds 32-bit microsecond limit for Varex " << id;
			return;
		}
		DWORD sync_time = static_cast<DWORD>(milli_seconds) * 1000U; // set in microseconds
		if (Acquisition_SetTimerSync(handle, &sync_time) == HIS_ALL_OK) {
			exposure_time = milli_seconds;
			PLOGI << "Exposure time for Varex " << id << " set to: "
				<< milli_seconds << " ms";
		}
		else {
			PLOGW << "Failed to set exposure time for Varex " << id
				<< " to: " << milli_seconds << " ms";
		}
	}

	uint32_t Detector::get_exposure_time() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		return exposure_time;
	}

	void Detector::set_gain(uint32_t new_gain) {
		std::lock_guard<std::mutex> lock(control_mutex_);
		if (new_gain >= 1 && new_gain <= 7) {
			if (Acquisition_SetCameraGain(handle, static_cast<WORD>(new_gain)) == HIS_ALL_OK) {
				gain = static_cast<WORD>(new_gain);
				PLOGI << "Gain for Varex " << id << " set to: " << new_gain;
			}
			else {
				PLOGW << "Failed to set gain for Varex " << id << " to: " << new_gain;
			}
		}
		else {
			PLOGW << "Could not set gain to " << new_gain << ". Value is out of range=[1, 7]";
		}
	}

	int Detector::get_gain() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		return static_cast<int>(gain);
	}

	void Detector::enable_external_trigger() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		if (Acquisition_SetFrameSyncMode(handle, HIS_SYNCMODE_EXTERNAL_TRIGGER) == HIS_ALL_OK) {
			PLOGI << "Set Varex " << id << " to external trigger";
			trigger_mode = TriggerMode::External;
		}
		else {
			PLOGW << "Failed to set Varex " << id << " to external trigger";
		}
	}

	void Detector::enable_internal_trigger() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		if (Acquisition_SetFrameSyncMode(handle, HIS_SYNCMODE_INTERNAL_TIMER) == HIS_ALL_OK) {
			PLOGI << "Set Varex " << id << " to internal trigger";
			trigger_mode = TriggerMode::Internal;
		}
		else {
			PLOGW << "Failed to set Varex " << id << " to internal trigger";
		}
	}

	TriggerMode Detector::get_trigger_mode() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		return trigger_mode;
	}

	void Detector::start_acquisition() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		if (state == AcquisitionState::Collecting) {
			PLOGI << "Varex " << id << " is already collecting; ignoring duplicate start_acquisition";
			return;
		}
		{
			std::lock_guard<std::mutex> qlock(queue_mutex_);
			frame_queue_.clear();
			acq_generation_.fetch_add(1, std::memory_order_release);
		}
		buff_ind.store(0, std::memory_order_release);
		last_sec_frame_.store(0, std::memory_order_release);
		sec_frame_unreliable_.store(false, std::memory_order_release);
		// Sync baseline to the next train tick (bounded wait so offline COM port won't hang).
		// Only advance last_frame_train_id_ forward so a rapid stop/start can never duplicate a train ID.
		int64_t start_tid = static_cast<int64_t>(TrainUSB::get_current_train_id());
		int64_t synced_tid = start_tid;
		for (int waited_ms = 0; waited_ms < 350; ++waited_ms) {
			synced_tid = static_cast<int64_t>(TrainUSB::get_current_train_id());
			if (synced_tid > 0 && synced_tid != start_tid) {
				break;
			}
			Sleep(1);
		}
		if (synced_tid > 1) {
			int64_t baseline = synced_tid - 1;
			std::lock_guard<std::mutex> qlock(queue_mutex_);
			if (baseline > last_frame_train_id_) {
				last_frame_train_id_ = baseline;
			}
		}

		Acquisition_ResetFrameCnt(handle);
		if (Acquisition_Acquire_Image(handle, buff_frames, 0, HIS_SEQ_CONTINUOUS, NULL, NULL, NULL) == HIS_ALL_OK) {
			PLOGI << "Start acquisition for Varex " << id;
			state = AcquisitionState::Collecting;
		}
		else {
			PLOGW << "Failed to start acquisition for Varex " << id;
		}
	}

	void Detector::stop_acquisition() {
		std::lock_guard<std::mutex> lock(control_mutex_);
		if (Acquisition_Abort(handle) == HIS_ALL_OK) {
			PLOGI << "Stopped acquisition for Varex " << id;
			state = AcquisitionState::Idle;
		}
		else {
			PLOGW << "Failed to stop acquisition for Varex " << id;
		}
	}

	void Detector::set_streaming_target(const std::string& address, const std::string& port) {
		PLOGI << "Setting Streaming Target for Varex " << id << " to: " << address << ":" << port;
		{
			std::lock_guard<std::mutex> lock(queue_mutex_);
			streaming_address = address;
			streaming_port = port;
			++target_generation_;
		}
		queue_cv_.notify_one();
	}

	void Detector::set_reconnect_per_frame(bool enable) {
		{
			std::lock_guard<std::mutex> lock(queue_mutex_);
			reconnect_per_frame_ = enable;
			++target_generation_;
		}
		queue_cv_.notify_one();
	}

	void Detector::start_sender_thread() {
		if (!sender_thread_.joinable()) {
			{
				std::lock_guard<std::mutex> qlock(queue_mutex_);
				stop_sender_ = false;
			}
			sender_thread_ = std::thread(&Detector::sender_loop, this);
		}
	}

	void Detector::stop_sender_thread() {
		{
			std::lock_guard<std::mutex> qlock(queue_mutex_);
			stop_sender_ = true;
		}
		queue_cv_.notify_all();
		if (sender_thread_.joinable()) {
			sender_thread_.join();
		}
	}

	void Detector::increment_buffer_index() {
		uint16_t cur = buff_ind.load(std::memory_order_relaxed);
		cur++;
		if (buff_frames == 0 || cur >= buff_frames) {
			cur = 0;
		}
		buff_ind.store(cur, std::memory_order_release);
	}

	int64_t Detector::next_frame_seq() {
		return frame_count_.fetch_add(1, std::memory_order_acq_rel) + 1;
	}

	uint64_t Detector::current_acq_gen() const {
		return acq_generation_.load(std::memory_order_acquire);
	}

	uint16_t Detector::resolve_buffer_slot(UINT act_ret, DWORD dwSecFrame) {
		// In XISL HIS_SEQ_CONTINUOUS mode, Acquisition_GetActFrame returns:
		//   1st param (dwActAcqFrame): internal 2-frame hardware acquisition ping-pong (1..2)
		//   2nd param (dwActSecBuffFrame): 1-based destination buffer slot in acqbuffP (1..buff_frames)
		// Never index acqbuffP with dwActAcqFrame, or only slots 0 and 1 are ever read!
		// Self-check: a valid ring-buffer index must advance monotonically or wrap near buff_frames -> 1.
		// If dwSecFrame is 0, stuck constant, or wraps prematurely (e.g. 2->1 on a 50-slot buffer),
		// latch fallback to sequential buff_ind (0..buff_frames-1).
		if (buff_frames == 0) {
			return 0;
		}
		uint16_t slot = buff_ind.load(std::memory_order_acquire);
		if (act_ret == HIS_ALL_OK && dwSecFrame > 0 && !sec_frame_unreliable_.load(std::memory_order_acquire)) {
			DWORD prev_sec = last_sec_frame_.exchange(dwSecFrame, std::memory_order_acq_rel);
			const DWORD wrap_margin = (buff_frames > 8) ? 4U : 1U;
			const bool valid_advance = (prev_sec == 0)
				|| (dwSecFrame > prev_sec)
				|| (buff_frames == 1)
				|| (prev_sec + wrap_margin >= buff_frames && dwSecFrame <= wrap_margin);
			if (valid_advance) {
				slot = static_cast<uint16_t>((dwSecFrame - 1) % buff_frames);
			}
			else {
				sec_frame_unreliable_.store(true, std::memory_order_release);
				PLOGW << "Det " << id << " dwSecFrame did not advance across ring buffer ("
					<< prev_sec << " -> " << dwSecFrame << " with buff_frames=" << buff_frames
					<< "); falling back to sequential buff_ind=" << slot;
			}
		}
		buff_ind.store(static_cast<uint16_t>((slot + 1) % buff_frames), std::memory_order_release);
		return slot;
	}

	int64_t Detector::resolve_frame_train_id(int64_t current_train_id) {
		// At 10 Hz external trigger with 100 ms exposure, the frame delivered in
		// frame_callback was exposed on (current_train_id - 1).
		// Serial train-ID packets can be delayed by USB/OS latency, never early.
		// Enforcing frame_tid = max(current_train_id - 1, last_frame_train_id_ + 1)
		// guarantees strictly increasing, unique train IDs per frame so Karabo never
		// silently drops a frame due to a duplicate train ID, while snapping back to
		// exact (current_train_id - 1) whenever serial is on time or after a gap.
		std::lock_guard<std::mutex> qlock(queue_mutex_);
		if (last_frame_train_id_ <= 0 && current_train_id <= 1) {
			return 0;
		}
		int64_t desired_tid = (current_train_id > 1) ? (current_train_id - 1) : 0;
		int64_t frame_tid = (last_frame_train_id_ > 0 && desired_tid <= last_frame_train_id_)
			? (last_frame_train_id_ + 1)
			: desired_tid;
		last_frame_train_id_ = frame_tid;
		return frame_tid;
	}

	void Detector::enqueue_frame(const FrameJob& job) {
		// Keep 4 slots of headroom between sender copy and XISL DMA writes
		const size_t max_queued = (buff_frames > 4) ? static_cast<size_t>(buff_frames - 4) : 1;
		{
			std::lock_guard<std::mutex> qlock(queue_mutex_);
			while (frame_queue_.size() >= max_queued) {
				frame_queue_.pop_front();
				++dropped_overruns_;
			}
			frame_queue_.push_back(job);
		}
		queue_cv_.notify_one();
	}

	void Detector::close_streaming_socket() {
		if (streaming_socket != INVALID_SOCKET) {
			closesocket(streaming_socket);
			streaming_socket = INVALID_SOCKET;
		}
	}

	bool Detector::ensure_connected(const std::string& address, const std::string& port) {
		if (address.empty() || port.empty()) {
			return false;
		}
		if (streaming_socket != INVALID_SOCKET) {
			return true;
		}
		try {
			streaming_socket = connect_to_server(address.c_str(), port.c_str());
			PLOGI << "Det " << id << " connected to streaming target " << address << ":" << port;
			return true;
		}
		catch (const std::exception& e) {
			PLOGW << "Det " << id << " could not connect to " << address << ":" << port
				<< " (" << e.what() << ")";
			streaming_socket = INVALID_SOCKET;
			return false;
		}
	}

	bool Detector::transmit_frame(
		const FrameJob& job,
		const char* pixel_ptr,
		const std::string& address,
		const std::string& port,
		bool reconnect_each_frame)
	{
		if (address.empty() || port.empty()) {
			return true;
		}

		const size_t image_bytes = static_cast<size_t>(BYTESPERFRAME(this));
		const int64_t train_id = job.train_id;

		if (reconnect_each_frame) {
			close_streaming_socket();
			if (!ensure_connected(address, port)) {
				return false;
			}
			bool ok = send_all(streaming_socket, reinterpret_cast<const char*>(&train_id), sizeof(train_id))
				&& send_all(streaming_socket, pixel_ptr, image_bytes);
			if (!ok) {
				PLOGW << "Det " << id << " failed sending frame for train_id " << train_id
					<< " (WSA error " << WSAGetLastError() << ")";
			}
			// Close immediately so an EOF-delimited receiver gets the frame without waiting for the next one
			close_streaming_socket();
			return ok;
		}

		// Persistent TCP mode: detect if peer cleanly closed/reset socket since last frame
		if (streaming_socket != INVALID_SOCKET && is_socket_closed_by_peer(streaming_socket)) {
			PLOGD << "Det " << id << " streaming peer closed connection; reconnecting...";
			close_streaming_socket();
		}

		for (int attempt = 0; attempt < 2; ++attempt) {
			bool was_existing = (streaming_socket != INVALID_SOCKET);
			if (!ensure_connected(address, port)) {
				return false;
			}

			bool ok = send_all(streaming_socket, reinterpret_cast<const char*>(&train_id), sizeof(train_id))
				&& send_all(streaming_socket, pixel_ptr, image_bytes);
			if (ok) {
				return true;
			}

			int err = WSAGetLastError();
			PLOGW << "Det " << id << " send failed for train_id " << train_id
				<< " (WSA error " << err << "); closing socket";
			close_streaming_socket();

			// If we failed on an already-open socket, retry once on a fresh connection
			if (!was_existing) {
				break;
			}
		}
		return false;
	}

	void Detector::sender_loop() {
		uint64_t last_generation = 0;
		uint64_t last_acq_gen = 0;
		std::string cur_address;
		std::string cur_port;
		bool cur_reconnect_per_frame = false;

		// Runtime frame-uniqueness self-check (catches stale/ping-pong buffer reads immediately)
		std::array<uint64_t, 4> recent_hashes = { 0, 0, 0, 0 };
		size_t recent_hash_count = 0;
		size_t recent_hash_pos = 0;
		uint64_t unique_streak = 0;
		uint64_t duplicate_frames = 0;
		bool uniqueness_confirmed = false;

		while (true) {
			FrameJob job;
			bool has_job = false;
			size_t queue_depth = 0;
			uint64_t overruns = 0;
			uint64_t latest_generation = 0;

			{
				std::unique_lock<std::mutex> qlock(queue_mutex_);
				queue_cv_.wait(qlock, [this, last_generation]() {
					return stop_sender_ || !frame_queue_.empty() || target_generation_ != last_generation;
				});

				if (stop_sender_) {
					break;
				}

				latest_generation = target_generation_;
				if (latest_generation != last_generation) {
					cur_address = streaming_address;
					cur_port = streaming_port;
					cur_reconnect_per_frame = reconnect_per_frame_;
				}

				if (!frame_queue_.empty()) {
					job = frame_queue_.front();
					frame_queue_.pop_front();
					has_job = true;
					queue_depth = frame_queue_.size();
				}
				overruns = dropped_overruns_;
				dropped_overruns_ = 0;
			}

			if (overruns > 0) {
				PLOGW << "Det " << id << " ring buffer overrun: dropped " << overruns
					<< " frame(s) because network streaming fell behind acquisition!";
			}

			if (latest_generation != last_generation) {
				last_generation = latest_generation;
				close_streaming_socket();
				if (!cur_address.empty() && !cur_port.empty() && !cur_reconnect_per_frame) {
					ensure_connected(cur_address, cur_port);
				}
			}

			if (!has_job) {
				continue;
			}

			// Copy frame out of the XISL DMA ring buffer into private send_bufP before blocking network I/O,
			// checking before and after to guarantee XISL has not lapped this slot or restarted acquisition.
			auto is_lapped = [this, &job]() -> bool {
				if (acq_generation_.load(std::memory_order_acquire) != job.acq_gen) {
					return true;
				}
				int64_t latest_seq = frame_count_.load(std::memory_order_acquire);
				return (latest_seq - job.frame_seq) >= static_cast<int64_t>(buff_frames - 1);
			};

			if (is_lapped()) {
				PLOGW << "Det " << id << " skipping overwritten ring-buffer frame for train_id " << job.train_id;
				continue;
			}

			const size_t image_bytes = static_cast<size_t>(BYTESPERFRAME(this));
			const PixelT* src_ptr = acqbuffP + static_cast<size_t>(job.buf_ind) * PIXELSPERFRAME(this);
			std::memcpy(send_bufP, src_ptr, image_bytes);

			if (is_lapped()) {
				PLOGW << "Det " << id << " ring buffer lapped during copy for train_id " << job.train_id << "; dropping torn frame";
				continue;
			}

			// Verify copied pixel data is genuinely a fresh frame (not a repeated/stale ring slot).
			if (job.acq_gen != last_acq_gen) {
				last_acq_gen = job.acq_gen;
				recent_hashes.fill(0);
				recent_hash_count = 0;
				recent_hash_pos = 0;
				unique_streak = 0;
				duplicate_frames = 0;
				uniqueness_confirmed = false;
			}
			const uint64_t frame_hash = fast_frame_hash(send_bufP, PIXELSPERFRAME(this));
			bool is_duplicate = false;
			for (size_t hi = 0; hi < recent_hash_count; ++hi) {
				if (recent_hashes[hi] == frame_hash) {
					is_duplicate = true;
					break;
				}
			}
			recent_hashes[recent_hash_pos] = frame_hash;
			recent_hash_pos = (recent_hash_pos + 1) % recent_hashes.size();
			if (recent_hash_count < recent_hashes.size()) {
				++recent_hash_count;
			}
			if (is_duplicate) {
				++duplicate_frames;
				unique_streak = 0;
				if (duplicate_frames <= 5 || duplicate_frames % 50 == 0) {
					PLOGE << "Det " << id << " STALE/DUPLICATE PIXEL FRAME detected! (count=" << duplicate_frames
						<< ", frame=" << job.frame_seq
						<< ", train_id=" << job.train_id
						<< ", slot=" << job.buf_ind
						<< ", dwActFrame=" << job.act_frame
						<< ", dwSecFrame=" << job.sec_frame
						<< ", hash=0x" << std::hex << frame_hash << std::dec << ")";
				}
			}
			else {
				++unique_streak;
				if (!uniqueness_confirmed && unique_streak >= 10) {
					uniqueness_confirmed = true;
					PLOGI << "Det " << id << " frame-uniqueness self-check PASSED (10/10 unique frames, "
						<< "last slot=" << job.buf_ind
						<< ", dwActFrame=" << job.act_frame
						<< ", dwSecFrame=" << job.sec_frame << ")";
				}
			}

			if (job.train_id <= 0) {
				if (job.frame_seq % 10 == 1) {
					PLOGW << "Det " << id << " waiting for valid TrainID from COM port; skipping frame " << job.frame_seq;
				}
				continue;
			}

			if (job.frame_seq <= 5 || job.train_id % 10 == 0) {
				PLOGI
					<< "Det " << id
					<< " frame: " << job.frame_seq
					<< ", " << job.hw_frame_cnt
					<< " dwActFrame: " << job.act_frame
					<< " dwSecFrame: " << job.sec_frame
					<< " slot: " << job.buf_ind
					<< " exposure time: " << job.real_int_ms << ","
					<< job.real_int_us << " ms"
					<< " train id: " << job.train_id
					<< " (queued: " << queue_depth << ")";
			}
			else {
				PLOGD
					<< "Det " << id
					<< " frame: " << job.frame_seq
					<< ", " << job.hw_frame_cnt
					<< " dwActFrame: " << job.act_frame
					<< " dwSecFrame: " << job.sec_frame
					<< " slot: " << job.buf_ind
					<< " exposure time: " << job.real_int_ms << ","
					<< job.real_int_us << " ms"
					<< " train id: " << job.train_id
					<< " (queued: " << queue_depth << ")";
			}

			transmit_frame(job, reinterpret_cast<const char*>(send_bufP), cur_address, cur_port, cur_reconnect_per_frame);
		}

		close_streaming_socket();
	}

	void CALLBACK frame_callback(HACQDESC detector_handle)
	{
		// Capture train ID immediately upon frame arrival
		int64_t current_train_id = static_cast<int64_t>(TrainUSB::get_current_train_id());

		Detector* detector = nullptr;
		Acquisition_GetAcqData(detector_handle, reinterpret_cast<void**>(&detector));
		if (detector == nullptr) {
			Acquisition_SetReady(detector_handle, TRUE);
			return;
		}

		int64_t train_id = detector->resolve_frame_train_id(current_train_id);

		CHwHeaderInfo Info;
		CHwHeaderInfoEx InfoEx;
		std::memset(&Info, 0, sizeof(Info));
		std::memset(&InfoEx, 0, sizeof(InfoEx));
		Acquisition_GetLatestFrameHeader(detector_handle, &Info, &InfoEx);

		DWORD dwActFrame = 0, dwSecFrame = 0;
		UINT act_ret = Acquisition_GetActFrame(detector_handle, &dwActFrame, &dwSecFrame);

		uint16_t slot = detector->resolve_buffer_slot(act_ret, dwSecFrame);

		FrameJob job;
		job.buf_ind = slot;
		job.train_id = train_id;
		job.frame_seq = detector->next_frame_seq();
		job.acq_gen = detector->current_acq_gen();
		job.hw_frame_cnt = InfoEx.wFrameCnt;
		job.real_int_ms = InfoEx.wRealInttime_milliSec;
		job.real_int_us = InfoEx.wRealInttime_microSec;
		job.act_frame = dwActFrame;
		job.sec_frame = dwSecFrame;

		detector->enqueue_frame(job);
		Acquisition_SetReady(detector_handle, TRUE);
	}

	long enable_logging()
	{
		unsigned int uiRet = HIS_ALL_OK;
		BOOL bEnableLoging = TRUE;
		BOOL consoleOnOff = TRUE;
		XislLoggingLevels xislLogLvl = LEVEL_TRACE;
		BOOL bPerformanceLogging = FALSE;

		uiRet = Acquisition_EnableLogging(bEnableLoging);
		if (uiRet != HIS_ALL_OK)
		{
			std::printf("Acquisition_EnableLogging Error nr.: %u\n", uiRet);
		}

		uiRet = Acquisition_SetLogOutput("log.txt", consoleOnOff);
		if (uiRet != HIS_ALL_OK)
		{
			std::printf("Acquisition_SetLogOutput Error nr.: %u\n", uiRet);
		}

		uiRet = Acquisition_SetLogLevel(xislLogLvl);
		if (uiRet != HIS_ALL_OK)
		{
			std::printf("Acquisition_SetLogLevel Error nr.: %u\n", uiRet);
		}

		uiRet = Acquisition_TogglePerformanceLogging(bPerformanceLogging);
		if (uiRet != HIS_ALL_OK)
		{
			std::printf("Acquisition_TogglePerformanceLogging Error nr.: %u\n", uiRet);
		}
		return static_cast<long>(uiRet);
	}

}
