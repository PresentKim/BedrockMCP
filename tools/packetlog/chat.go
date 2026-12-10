package main

import (
	"fmt"
	"io"
	"strings"

	"github.com/sandertv/gophertunnel/minecraft/protocol/packet"
)

var textTypeNames = []string{"raw", "chat", "translation", "popup", "jukebox", "tip", "system", "whisper",
	"announcement", "object_whisper", "object", "object_announcement"}

// chatLine renders a Text or CommandOutput packet as one readable line, or "" for other packets.
func chatLine(e entry, pk packet.Packet) string {
	prefix := fmt.Sprintf("#%d +%.3fs %s ", e.Number, float64(e.Micros)/1e6, e.dirName())
	switch pk := pk.(type) {
	case *packet.Text:
		kind := fmt.Sprintf("type%d", pk.TextType)
		if int(pk.TextType) < len(textTypeNames) {
			kind = textTypeNames[pk.TextType]
		}
		line := prefix + "[" + kind + "] "
		if pk.SourceName != "" {
			line += pk.SourceName + ": "
		}
		line += pk.Message
		if len(pk.Parameters) > 0 {
			line += " (" + strings.Join(pk.Parameters, ", ") + ")"
		}
		return line
	case *packet.CommandOutput:
		if len(pk.OutputMessages) == 0 {
			return prefix + fmt.Sprintf("[command] %d succeeded", pk.SuccessCount)
		}
		var parts []string
		for _, m := range pk.OutputMessages {
			status := "ok"
			if !m.Success {
				status = "error"
			}
			part := "[command " + status + "] " + m.Message
			if len(m.Parameters) > 0 {
				part += " (" + strings.Join(m.Parameters, ", ") + ")"
			}
			parts = append(parts, part)
		}
		return prefix + strings.Join(parts, " | ")
	}
	return ""
}

// runChat lists chat, system messages and command output after packet number `after`, the newest
// `last` of them, and ends with the number to pass as after next time.
func runChat(w io.Writer, c *capture, after uint64, last int) error {
	dec := newDecoder()
	var lines []string
	newest := after
	err := c.entries(after+1, 0, func(e entry) bool {
		newest = e.Number
		if e.ID != int16(packet.IDText) && e.ID != int16(packet.IDCommandOutput) {
			return true
		}
		b, err := c.read(e)
		if err != nil {
			return true
		}
		pk := dec.decode(e.ID, b.Body, e.outbound())
		if pk.Err != nil || pk.Packet == nil {
			lines = append(lines, fmt.Sprintf("#%d %s could not be decoded: %v", e.Number, nameOf(e), pk.Err))
			return true
		}
		if line := chatLine(e, pk.Packet); line != "" {
			lines = append(lines, line)
		}
		return true
	})
	if err != nil {
		return err
	}
	if last > 0 && len(lines) > last {
		fmt.Fprintf(w, "(%d older messages omitted)\n", len(lines)-last)
		lines = lines[len(lines)-last:]
	}
	if len(lines) == 0 {
		fmt.Fprintln(w, "no chat or command output")
	}
	for _, line := range lines {
		fmt.Fprintln(w, line)
	}
	fmt.Fprintf(w, "next: after=%d\n", newest)
	return nil
}
