// Snes9x++ native netplay: frame controller for rollback and delay-based play.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING).
// Generalizes VirtuaNES-K's Back Buffer (EmuThread.cpp, KNet::PollFrame) by the same author.

#include "rollback.h"

#include <string.h>

namespace snes9xpp {
namespace net {

namespace {
const uint32_t kNone = 0xffffffffu;
}

FrameController::FrameController()
	: source_(NULL), rollback_(false), spectator_(false), failed_(false), self_(0), delay_(0), window_(kDefaultRollbackFrames),
	  start_(0), next_(0), confirmed_(0), reported_(0), submitted_(0), rollbackFrom_(kNone), lastMask_(0),
	  rollbacks_(0), resimulated_(0), stalls_(0) {
	memset(lastPads_, 0, sizeof(lastPads_));
}

bool FrameController::Start(FrameSource& source, const StartInfo& info, const FrameCallbacks& callbacks) {
	source_ = &source;
	callbacks_ = callbacks;
	spectator_ = info.spectator || info.selfSlot < 0 || info.selfSlot >= kMaxPlayers;
	rollback_ = info.rollback && !spectator_;
	self_ = spectator_ ? kSpectatorSlot : info.selfSlot;
	delay_ = spectator_ ? 0 : info.delay[self_];
	if (delay_ < 0 || delay_ > kMaxDelay) delay_ = 0;
	window_ = info.rollbackFrames < 1 ? 1 : info.rollbackFrames > kMaxRollbackFrames ? kMaxRollbackFrames : info.rollbackFrames;
	start_ = next_ = confirmed_ = reported_ = info.startFrame;
	submitted_ = info.startFrame + static_cast<uint32_t>(delay_);
	rollbackFrom_ = kNone;
	memset(lastPads_, 0, sizeof(lastPads_));
	lastMask_ = info.activeMask;
	failed_ = false;
	error_.clear();
	rollbacks_ = resimulated_ = stalls_ = 0;
	for (int i = 0; i < kRing; ++i) {
		ring_[i] = Slot();
		ring_[i].frame = kNone;
	}
	if (!callbacks_.runVisible || (rollback_ && (!callbacks_.saveState || !callbacks_.loadState || !callbacks_.runSilent))) {
		Fail("The frame controller is missing emulator callbacks.");
		return false;
	}
	if (!info.state.empty() && !LoadHost(next_, info.state)) return false;
	return true;
}

TickResult FrameController::Fail(const std::string& message) {
	failed_ = true;
	if (error_.empty()) error_ = message;
	return TickResult::Failed;
}

bool FrameController::LoadHost(uint32_t frame, const Bytes& state) {
	const std::function<bool(uint32_t, const Bytes&)>& load = callbacks_.loadHostState ? callbacks_.loadHostState : callbacks_.loadState;
	if (!load || !load(frame, state)) {
		Fail("The emulator rejected the host's state.");
		return false;
	}
	return true;
}

bool FrameController::Pull(bool oneOnly) {
	ConfirmedFrame frame;
	for (;;) {
		const uint32_t low = reported_ < next_ ? reported_ : next_;
		if (confirmed_ - low >= kRing - 1) break;
		if (oneOnly && static_cast<int32_t>(confirmed_ - next_) > 0) break;
		if (!source_->TakeConfirmed(frame)) break;
		if (frame.frame != confirmed_) {
			Fail("The host sent frames out of order.");
			return false;
		}
		Slot& slot = At(confirmed_);
		if (slot.frame != confirmed_) {
			slot.frame = confirmed_;
			slot.simulated = slot.hasState = slot.hasLocal = false;
			slot.local = 0;
		}
		if (slot.simulated && (!frame.state.empty() || memcmp(slot.pads, frame.pads, sizeof(slot.pads)) || slot.mask != frame.activeMask)) {
			if (rollbackFrom_ == kNone || static_cast<int32_t>(confirmed_ - rollbackFrom_) < 0) rollbackFrom_ = confirmed_;
		}
		memcpy(lastPads_, frame.pads, sizeof(lastPads_));
		lastMask_ = frame.activeMask;
		slot.final.frame = frame.frame;
		memcpy(slot.final.pads, frame.pads, sizeof(frame.pads));
		slot.final.activeMask = frame.activeMask;
		slot.final.chat.swap(frame.chat);
		slot.final.state.swap(frame.state);
		frame.chat.clear();
		frame.state.clear();
		slot.confirmed = true;
		++confirmed_;
	}
	return true;
}

void FrameController::Predict(uint32_t frame, uint16_t pads[kMaxPlayers], uint8_t& mask) {
	memcpy(pads, lastPads_, sizeof(lastPads_));
	mask = lastMask_;
	if (!spectator_) {
		const Slot& slot = At(frame);
		pads[self_] = slot.frame == frame && slot.hasLocal ? slot.local : 0;
	}
}

bool FrameController::RunFrame(uint32_t frame, bool visible) {
	Slot& slot = At(frame);
	if (slot.frame != frame) {
		slot.frame = frame;
		slot.confirmed = slot.simulated = slot.hasState = slot.hasLocal = false;
		slot.local = 0;
	}
	uint16_t pads[kMaxPlayers];
	uint8_t mask;
	if (slot.confirmed) {
		if (!slot.final.state.empty() && !LoadHost(frame, slot.final.state)) return false;
		memcpy(pads, slot.final.pads, sizeof(pads));
		mask = slot.final.activeMask;
	} else {
		if (rollback_) {
			if (!callbacks_.saveState(frame, slot.state)) {
				Fail("The emulator could not save a rollback state.");
				return false;
			}
			slot.hasState = true;
		}
		Predict(frame, pads, mask);
	}
	memcpy(slot.pads, pads, sizeof(pads));
	slot.mask = mask;
	slot.simulated = true;
	if (visible) callbacks_.runVisible(frame, pads, mask);
	else callbacks_.runSilent(frame, pads, mask);
	return true;
}

bool FrameController::Resimulate() {
	if (rollbackFrom_ == kNone) return true;
	const uint32_t from = rollbackFrom_;
	rollbackFrom_ = kNone;
	if (static_cast<int32_t>(from - next_) >= 0) return true;
	Slot& first = At(from);
	if (first.final.state.empty()) {
		if (first.frame != from || !first.hasState) {
			Fail("The rollback state for a mispredicted frame is missing.");
			return false;
		}
		if (!callbacks_.loadState(from, first.state)) {
			Fail("The emulator could not load a rollback state.");
			return false;
		}
	}
	++rollbacks_;
	for (uint32_t frame = from; frame != next_; ++frame) {
		if (!RunFrame(frame, false)) return false;
		++resimulated_;
	}
	return true;
}

void FrameController::Report() {
	const uint32_t end = static_cast<int32_t>(confirmed_ - next_) < 0 ? confirmed_ : next_;
	while (reported_ != end) {
		Slot& slot = At(reported_);
		if (callbacks_.confirmed) callbacks_.confirmed(slot.final);
		slot.hasState = false;
		slot.final.chat.clear();
		Bytes().swap(slot.final.state);
		++reported_;
	}
}

void FrameController::ServeJoin() {
	uint32_t want;
	if (!source_->JoinStateWanted(want)) return;
	// The host stops confirming frames at `want` until it has the state.
	if (static_cast<int32_t>(confirmed_ - want) < 0 || static_cast<int32_t>(next_ - want) < 0) return;
	Bytes state, save;
	if (want != next_) {
		const Slot& slot = At(want);
		if (slot.frame != want || !slot.hasState) {
			Fail("The state for a late joiner is missing.");
			return;
		}
		state = slot.state;
	} else if (!callbacks_.saveState || !callbacks_.saveState(want, state)) {
		Fail("The emulator could not save the state for a late joiner.");
		return;
	}
	if (callbacks_.captureSave) callbacks_.captureSave(save);
	source_->ProvideJoinState(want, state, save);
}

void FrameController::Submit(uint16_t pad) {
	if (spectator_) return;
	while (static_cast<int32_t>(submitted_ - (next_ + static_cast<uint32_t>(delay_))) <= 0) {
		Slot& slot = At(submitted_);
		if (slot.frame != submitted_) {
			slot.frame = submitted_;
			slot.confirmed = slot.simulated = slot.hasState = false;
		}
		slot.local = pad;
		slot.hasLocal = true;
		source_->SubmitInput(submitted_, pad);
		++submitted_;
	}
}

TickResult FrameController::Tick(uint16_t localPad, unsigned waitMs) {
	if (failed_ || !source_) return TickResult::Failed;
	if (rollback_) {
		if (!Pull(false) || !Resimulate()) return TickResult::Failed;
		ServeJoin();
		if (failed_) return TickResult::Failed;
		Report();
		if (static_cast<int32_t>(next_ - confirmed_) >= window_) {
			if (waitMs) {
				source_->WaitConfirmed(waitMs);
				if (!Pull(false) || !Resimulate()) return TickResult::Failed;
				ServeJoin();
				if (failed_) return TickResult::Failed;
				Report();
			}
			if (static_cast<int32_t>(next_ - confirmed_) >= window_) {
				if (source_->Ended()) return TickResult::Ended;
				++stalls_;
				return TickResult::Stalled;
			}
		}
		Submit(localPad);
		if (!RunFrame(next_, true)) return TickResult::Failed;
		++next_;
		Report();
		return TickResult::Ran;
	}

	Submit(localPad);
	if (!Pull(true)) return TickResult::Failed;
	ServeJoin();
	if (failed_) return TickResult::Failed;
	if (static_cast<int32_t>(confirmed_ - next_) <= 0 && waitMs) {
		source_->WaitConfirmed(waitMs);
		if (!Pull(true)) return TickResult::Failed;
		ServeJoin();
		if (failed_) return TickResult::Failed;
	}
	if (static_cast<int32_t>(confirmed_ - next_) <= 0) {
		if (source_->Ended()) return TickResult::Ended;
		++stalls_;
		return TickResult::Stalled;
	}
	if (!RunFrame(next_, true)) return TickResult::Failed;
	++next_;
	Report();
	return TickResult::Ran;
}

} // namespace net
} // namespace snes9xpp
