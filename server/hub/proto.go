package hub

import (
	"encoding/binary"
	"errors"
)

// The numbers in src/shared/hubproto.h.
const (
	Proto = 1

	MsgHello         = 1
	MsgSetName       = 2
	MsgStatus        = 3
	MsgLobbyCreate   = 4
	MsgLobbyJoin     = 5
	MsgLobbyLeave    = 6
	MsgLobbyMap      = 7
	MsgChat          = 8
	MsgReport        = 9
	MsgFinish        = 10
	MsgPos           = 11
	MsgSpectate      = 12
	MsgView          = 13
	MsgViewData      = 14
	MsgRunTime       = 15
	MsgBoard         = 16
	MsgReplay        = 17
	MsgGetMap        = 18
	MsgGetThumb      = 19
	MsgLegacy        = 20
	MsgAway          = 21
	MsgBoardSummary  = 22
	MsgViewEnd       = 23
	MsgShare         = 24
	MsgShareData     = 25
	MsgSharedList    = 26
	MsgSharedGet     = 27
	MsgServer        = 28
	MsgGetMapVersion = 29

	MsgWelcome          = 101
	MsgWitness          = 102
	MsgPlayer           = 103
	MsgGone             = 104
	MsgLobby            = 105
	MsgLobbyGone        = 106
	MsgChatFrom         = 107
	MsgNotice           = 108
	MsgFinished         = 109
	MsgResult           = 110
	MsgPosFrom          = 111
	MsgSpecRun          = 112
	MsgSpecData         = 113
	MsgSpecEnd          = 114
	MsgLobbyStat        = 115
	MsgBoardRows        = 116
	MsgFlagrunMaps      = 117
	MsgReplayData       = 118
	MsgMapData          = 119
	MsgRaceMaps         = 120
	MsgThumbData        = 121
	MsgRelease          = 122
	MsgLegacyData       = 123
	MsgBoardSummaryData = 124
	MsgSpecWait         = 125
	MsgShareState       = 126
	MsgShared           = 127
	MsgSharedRows       = 128
	MsgSharedData       = 129
	MsgServers          = 130

	StateMenu    = 0
	StatePlaying = 1
	StateRun     = 2

	// MsgAway's flags, also at the end of MsgPlayer
	AwayDND = 1 // do not disturb
	AwayAFK = 2 // no input for a while

	ChatGlobal  = 0
	ChatLobby   = 1
	ChatDiscord = 2 // MsgChatFrom only: a message from the Discord channel, to everyone

	Prologue = "speedbraten/1 hub"
)

type writer struct{ b []byte }

func (w *writer) u(v uint64)     { w.b = binary.AppendUvarint(w.b, v) }
func (w *writer) s(v int64)      { w.b = binary.AppendVarint(w.b, v) }
func (w *writer) bytes(p []byte) { w.b = append(w.b, p...) }
func (w *writer) str(v string)   { w.u(uint64(len(v))); w.b = append(w.b, v...) }

var errShort = errors.New("hub: malformed message")

// reader keeps the first error; every read after it returns zero values.
type reader struct {
	b   []byte
	err error
}

func (r *reader) u() uint64 {
	if r.err != nil {
		return 0
	}
	v, n := binary.Uvarint(r.b)
	// a non-minimal varint ends in a zero byte past the first one
	if n <= 0 || (n > 1 && r.b[n-1] == 0) {
		r.err = errShort
		return 0
	}
	r.b = r.b[n:]
	return v
}

func (r *reader) s() int64 {
	v := r.u()
	return int64(v>>1) ^ -int64(v&1)
}

func (r *reader) str(max int) string {
	n := r.u()
	if r.err != nil {
		return ""
	}
	if n > uint64(len(r.b)) || n > uint64(max) {
		r.err = errShort
		return ""
	}
	v := string(r.b[:n])
	r.b = r.b[n:]
	return v
}

func (r *reader) done() error {
	if r.err == nil && len(r.b) != 0 {
		r.err = errShort
	}
	return r.err
}
