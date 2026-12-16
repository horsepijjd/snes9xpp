// Snes9x++ native netplay: frame controller for rollback and delay-based play.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).
// Generalizes VirtuaNES-K's Back Buffer (EmuThread.cpp, KNet::PollFrame) by the same author.
//
// The controller drives the emulator through callbacks and talks to the network through a
// FrameSource (normally a Session). It never touches emulator globals itself.

#ifndef SNES9XPP_NET_ROLLBACK_H
#define SNES9XPP_NET_ROLLBACK_H

#include "net.h"

#include <functional>
#include <string>

namespace snes9xpp {
namespace net {

struct FrameCallbacks {
	// Saves the complete emulator state at the start of `frame`.
	std::function<bool(uint32_t frame, Bytes& state)> saveState;
	// Restores a state that saveState produced for `frame`.
	std::function<bool(uint32_t frame, const Bytes& state)> loadState;
	// Loads a state from the host before `frame` runs (start state, late-join state, host state
	// load). Optional: loadState is used when empty.
	std::function<bool(uint32_t frame, const Bytes& state)> loadHostState;
	// Emulates one frame without presenting video or sound (rollback re-simulation).
	std::function<void(uint32_t frame, const uint16_t pads[kMaxPlayers], uint8_t activeMask)> runSilent;
	// Emulates the one frame per Tick that is presented.
	std::function<void(uint32_t frame, const uint16_t pads[kMaxPlayers], uint8_t activeMask)> runVisible;
	// Optional. Called once per frame, in order, after the frame was emulated with its confirmed
	// input: record movie input and chat subtitles here.
	std::function<void(const ConfirmedFrame& frame)> confirmed;
	// Optional, host: the battery save sent with a late joiner's state.
	std::function<void(Bytes& save)> captureSave;
};

enum class TickResult {
	Ran,      // one frame was presented
	Stalled,  // waiting for remote input; present the previous frame again
	Ended,    // the session ended normally or a peer left
	Failed    // a callback failed (Error() explains)
};

class FrameController {
public:
	FrameController();
	// info comes from Session::TakeStartInfo. Loads info.state through loadHostState when present.
	bool Start(FrameSource& source, const StartInfo& info, const FrameCallbacks& callbacks);
	// Call once per frame period with the local player-1 pad. waitMs: how long to wait for remote
	// input before reporting Stalled (0 polls).
	TickResult Tick(uint16_t localPad, unsigned waitMs);

	uint32_t NextFrame() const { return next_; }       // the frame the next Tick runs
	uint32_t ConfirmedFrames() const { return confirmed_; } // frames below this are confirmed
	bool Rollback() const { return rollback_; }
	unsigned Rollbacks() const { return rollbacks_; }         // statistics
	unsigned ResimulatedFrames() const { return resimulated_; }
	unsigned Stalls() const { return stalls_; }
	const std::string& Error() const { return error_; }

private:
	enum { kRing = 64 };
	struct Slot {
		Slot() : frame(0), confirmed(false), simulated(false), hasState(false), hasLocal(false), local(0), mask(0) {
			pads[0] = pads[1] = pads[2] = pads[3] = 0;
		}
		uint32_t frame;
		bool confirmed, simulated, hasState, hasLocal;
		uint16_t local;
		uint16_t pads[kMaxPlayers]; // used for the last simulation
		uint8_t mask;
		ConfirmedFrame final;
		Bytes state;
	};
	Slot& At(uint32_t frame) { return ring_[frame % kRing]; }
	bool Pull(bool oneOnly);
	bool Resimulate();
	bool RunFrame(uint32_t frame, bool visible);
	void Predict(uint32_t frame, uint16_t pads[kMaxPlayers], uint8_t& mask);
	void Report();
	void ServeJoin();
	void Submit(uint16_t pad);
	bool LoadHost(uint32_t frame, const Bytes& state);
	TickResult Fail(const std::string& message);

	FrameSource* source_;
	FrameCallbacks callbacks_;
	Slot ring_[kRing];
	bool rollback_, spectator_, failed_;
	int self_, delay_, window_;
	uint32_t start_, next_, confirmed_, reported_, submitted_, rollbackFrom_;
	uint16_t lastPads_[kMaxPlayers];
	uint8_t lastMask_;
	unsigned rollbacks_, resimulated_, stalls_;
	std::string error_;
};

} // namespace net
} // namespace snes9xpp

#endif
