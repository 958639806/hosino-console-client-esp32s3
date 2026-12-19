package main

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/beilunyang/openhongguo/sdk"
	"github.com/beilunyang/openhongguo/sdk/model"
)

const (
	seriesID  = "7000000000000000001"
	episodeID = "7000000000000000002"
	otherID   = "7000000000000000003"
	mp4       = "https://v1-hgweb.qznovelvod.com/fixture.mp4"
)

var play = request{Op: "play", SeriesID: seriesID, EpisodeID: episodeID, Number: 6}

type fixture struct {
	details           []model.SeriesDetail
	model             *model.Playback
	catErr, playErr   error
	catalogues, plays int
}

func sample() *fixture {
	return &fixture{
		details: []model.SeriesDetail{{
			Series:   &model.Series{SeriesSummary: model.SeriesSummary{ID: seriesID, Title: " 示例 ", EpisodeCount: 106}},
			Episodes: []model.Episode{{ID: episodeID, Number: 6, SeriesID: seriesID, Playable: true}, {ID: otherID, Number: 2, SeriesID: seriesID}},
		}},
		model: &model.Playback{EpisodeID: episodeID, MediaType: "video", Streams: []model.Stream{{URL: mp4}}},
	}
}

func (f *fixture) GetSeriesBatch(_ context.Context, ids []string) ([]model.SeriesDetail, error) {
	f.catalogues++
	if len(ids) != 1 || ids[0] != seriesID {
		return nil, errors.New("bad series")
	}
	return f.details, f.catErr
}

func (f *fixture) ResolvePlayback(_ context.Context, id string, _ sdk.PlaybackOptions) (*model.Playback, error) {
	f.plays++
	if id != episodeID {
		return nil, errors.New("bad episode")
	}
	return f.model, f.playErr
}

func TestCatalogueIsMetadataOnly(t *testing.T) {
	f := sample()
	f.details[0].Episodes[0].CoverURL = "private-cover"
	resp := handle(context.Background(), f, request{Op: "catalogue", SeriesID: seriesID})
	if resp.Status != "ready" || resp.Total != 106 || resp.Title != "示例" || len(resp.Items) != 2 ||
		resp.Items[0] != (episode{2, otherID, false}) || resp.Items[1] != (episode{6, episodeID, true}) ||
		f.catalogues != 1 || f.plays != 0 {
		t.Fatalf("wrong catalogue: %+v", resp)
	}
	raw, _ := json.Marshal(resp)
	if strings.Contains(string(raw), "private") || strings.Contains(string(raw), "url") {
		t.Fatal("unexpected metadata")
	}
}

func TestInvalidRequestNeverQueries(t *testing.T) {
	for _, q := range []request{
		{}, {Op: "catalogue", SeriesID: "123"}, {Op: "catalogue", SeriesID: seriesID, EpisodeID: episodeID},
		{Op: "play", SeriesID: seriesID, Number: 6}, {Op: "play", SeriesID: seriesID, EpisodeID: episodeID, Number: 4097},
		{Op: "play", SeriesID: seriesID, EpisodeID: episodeID, Number: -1}, {Op: "reset", SeriesID: seriesID},
	} {
		f := sample()
		if got := handle(context.Background(), f, q); got.Status != "error" || f.catalogues != 0 || f.plays != 0 {
			t.Fatal("unexpected client call")
		}
	}
}

func TestPlayRequiresMatchingAvailableEpisode(t *testing.T) {
	cases := map[string]func(*fixture){
		"no series":            func(f *fixture) { f.details = nil },
		"nil series":           func(f *fixture) { f.details[0].Series = nil },
		"another series":       func(f *fixture) { f.details[0].Series.ID = otherID },
		"age gate":             func(f *fixture) { f.details[0].Series.AgeGate = 1 },
		"paid":                 func(f *fixture) { f.details[0].Series.PayType = model.PayVip },
		"unknown pay type":     func(f *fixture) { f.details[0].Series.PayType = 777 },
		"disabled":             func(f *fixture) { f.details[0].Episodes[0].Playable = false },
		"wrong series ID":      func(f *fixture) { f.details[0].Episodes[0].SeriesID = otherID },
		"wrong episode number": func(f *fixture) { f.details[0].Episodes[0].Number = 7 },
		"invalid episode ID":   func(f *fixture) { f.details[0].Episodes[0].ID = "0" },
		"duplicate episode ID": func(f *fixture) { f.details[0].Episodes[1].ID = episodeID },
		"duplicate number":     func(f *fixture) { f.details[0].Episodes[1].Number = 6 },
		"number exceeds total": func(f *fixture) { f.details[0].Series.EpisodeCount = 5 },
		"total exceeds limit":  func(f *fixture) { f.details[0].Series.EpisodeCount = 4097 },
		"server declined":      func(f *fixture) { f.catErr = sdk.ErrDeviceRejected },
	}
	for name, change := range cases {
		t.Run(name, func(t *testing.T) {
			f := sample()
			change(f)
			got := handle(context.Background(), f, play)
			if got.Status != "error" || got.URL != "" || f.plays != 0 || f.catalogues != 1 {
				t.Fatalf("unsafe lookup for %s", name)
			}
		})
	}
}

func TestClearStreamSelection(t *testing.T) {
	f := sample()
	f.model.Streams = []model.Stream{
		{URL: mp4, Protected: true, Bitrate: 1},
		{URL: mp4, Encryption: "unknown", Bitrate: 2},
		{URL: mp4, HLS: true, Bitrate: 3},
		{URL: mp4, Bitrate: 1000},
		{URL: "https://v3.fqnovelvod.com/test?mime_type=video_mp4", Bitrate: 450},
	}
	got := handle(context.Background(), f, play)
	if got.Status != "ready" || got.URL != f.model.Streams[4].URL || got.Encrypted == nil || *got.Encrypted ||
		got.SeriesID != seriesID || got.EpisodeID != episodeID || got.Number != 6 || f.plays != 1 || f.catalogues != 1 {
		t.Fatal("did not select the expected stream")
	}
	raw, _ := json.Marshal(got)
	if !strings.Contains(string(raw), `"encrypted":false`) {
		t.Fatal("explicit encrypted=false required")
	}
}

func TestUpstreamExpiryPassesThroughOnlyForClearMP4(t *testing.T) {
	now := time.Now().Unix()
	for _, tc := range []struct {
		name      string
		expiry    int64
		protected bool
		wantError string
	}{
		{"unspecified", 0, false, ""},
		{"short", now + 60, false, ""},
		{"long", now + 5400, false, ""},
		{"negative", -1, false, "unavailable"},
		{"expired", now - 1, false, "unavailable"},
		{"margin", now + expiryMargin, false, "unavailable"},
		{"milliseconds", (now + 5400) * 1000, false, "unavailable"},
		{"overflow", 1<<63 - 1, false, "unavailable"},
		{"protected", now + 5400, true, "protected"},
		{"protected expired", now - 1, true, "protected"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			f := sample()
			f.model.ExpiresAt = tc.expiry
			f.model.Protected = tc.protected
			got := handle(context.Background(), f, play)
			raw, err := json.Marshal(got)
			if err != nil {
				t.Fatal(err)
			}
			var fields map[string]json.RawMessage
			if err := json.Unmarshal(raw, &fields); err != nil {
				t.Fatal(err)
			}
			_, present := fields["expires_at"]
			if got.Error != tc.wantError || f.plays != 1 || f.catalogues != 1 {
				t.Fatal("unexpected expiry handling")
			}
			if tc.wantError != "" {
				if present || got.URL != "" || got.Status != "error" {
					t.Fatal("rejected result exposed media")
				}
			} else if got.Status != "ready" || got.URL != mp4 || got.ExpiresAt != tc.expiry || present != (tc.expiry != 0) {
				t.Fatal("SDK expiry changed or was invented")
			}
		})
	}
}

func TestBackupInheritsTheSameUpstreamDeadline(t *testing.T) {
	f := sample()
	f.model.ExpiresAt = time.Now().Unix() + 90
	f.model.Streams = []model.Stream{{BackupURL: mp4}}
	got := handle(context.Background(), f, play)
	if got.URL != mp4 || got.ExpiresAt != f.model.ExpiresAt {
		t.Fatal("backup lost upstream deadline")
	}
}

func TestBackupBelongsToTheSameClearStream(t *testing.T) {
	const backup = "https://v2.fqnovelvod.com/video?mime_type=video_mp4"
	const invalid = "https://invalid.example/video.mp4"
	for _, tc := range []struct {
		name               string
		stream             model.Stream
		wantURL, wantError string
	}{
		{"prefer primary", model.Stream{URL: mp4, BackupURL: backup}, mp4, ""},
		{"no primary", model.Stream{BackupURL: backup}, backup, ""},
		{"invalid primary", model.Stream{URL: invalid, BackupURL: backup}, backup, ""},
		{"invalid backup", model.Stream{BackupURL: invalid}, "", "unavailable"},
		{"insecure backup", model.Stream{BackupURL: "http://v2.fqnovelvod.com/video.mp4"}, "", "unavailable"},
		{"bad type", model.Stream{BackupURL: mp4 + "?mime_type=audio"}, "", "unavailable"},
		{"manifest", model.Stream{BackupURL: "https://v1.qznovelvod.com/file.m3u8?mime_type=video_mp4"}, "", "unavailable"},
		{"dash manifest", model.Stream{BackupURL: "https://v1.qznovelvod.com/file.mpd?mime_type=video_mp4"}, "", "unavailable"},
		{"protected stream", model.Stream{URL: invalid, BackupURL: backup, Protected: true}, "", "protected"},
		{"encryption marker", model.Stream{URL: invalid, BackupURL: backup, Encryption: "unknown"}, "", "protected"},
		{"segmented", model.Stream{BackupURL: backup, Dash: true}, "", "unavailable"},
		{"playlist", model.Stream{BackupURL: backup, HLS: true}, "", "unavailable"},
		{"oversized", model.Stream{BackupURL: backup, Size: 129 << 20}, "", "unavailable"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			f := sample()
			f.model.Streams = []model.Stream{tc.stream}
			got := handle(context.Background(), f, play)
			if f.plays != 1 || got.URL != tc.wantURL || got.Error != tc.wantError ||
				(tc.wantError == "" && (got.Status != "ready" || got.Encrypted == nil || *got.Encrypted)) ||
				(tc.wantError != "" && (got.Status != "error" || got.Encrypted != nil)) {
				t.Fatal("unexpected backup selection")
			}
		})
	}
}

func TestBackupNeverOverridesProtection(t *testing.T) {
	f := sample()
	f.model.Streams = []model.Stream{{BackupURL: mp4, Protected: true}, {URL: "https://invalid.example/file.mp4"}}
	if got := handle(context.Background(), f, play); got.Error != "unavailable" || got.URL != "" {
		t.Fatal("borrowed an address from a different, protected representation")
	}
	f.model.Streams = []model.Stream{{BackupURL: mp4}}
	f.model.Protected = true
	if got := handle(context.Background(), f, play); got.Error != "protected" || got.URL != "" {
		t.Fatal("protected model must not expose a backup")
	}
	f.model.Protected = false
	f.playErr = sdk.ErrDRMProtected
	if got := handle(context.Background(), f, play); got.Error != "protected" || got.URL != "" {
		t.Fatal("protection error must take precedence over a returned model")
	}
}

func TestUnsupportedOrProtectedMedia(t *testing.T) {
	for name, change := range map[string]func(*model.Playback){
		"episode mismatch": func(p *model.Playback) { p.EpisodeID = otherID },
		"empty":            func(p *model.Playback) { p.Streams = nil },
		"protected model":  func(p *model.Playback) { p.Protected = true },
		"protected stream": func(p *model.Playback) { p.Streams[0].Protected = true },
		"encryption":       func(p *model.Playback) { p.Streams[0].Encryption = "unknown" },
		"dash":             func(p *model.Playback) { p.Streams[0].Dash = true },
		"hls":              func(p *model.Playback) { p.Streams[0].HLS = true },
		"separate audio":   func(p *model.Playback) { p.AudioURL = "separate" },
		"audio":            func(p *model.Playback) { p.MediaType = "audio" },
		"oversized":        func(p *model.Playback) { p.Streams[0].Size = 129 << 20 },
		"expired":          func(p *model.Playback) { p.ExpiresAt = time.Now().Unix() - 1 },
	} {
		t.Run(name, func(t *testing.T) {
			f := sample()
			change(f.model)
			got := handle(context.Background(), f, play)
			if got.Status != "error" || got.URL != "" || got.Encrypted != nil || f.plays != 1 {
				t.Fatal("unsafe media reported as clear")
			}
		})
	}
}

func TestRejectAmbiguousMediaLocations(t *testing.T) {
	for _, u := range []string{
		"https://localhost/media.mp4", "http://v1.qznovelvod.com/a.mp4", "https://v1.qznovelvod.com.evil.test/a.mp4",
		"https://x@v1.qznovelvod.com/a.mp4", "https://v1.qznovelvod.com:444/a.mp4", mp4 + "#fragment", mp4 + "\n",
		"https://v1.qznovelvod.com/master.m3u8", mp4 + "?mime_type=application%2Foctet-stream", mp4 + "?mime_type=video_mp4&mime_type=audio",
		"https://v1.qznovelvod.com/unknown", mp4 + "?x=" + strings.Repeat("a", 8192),
	} {
		if clearMP4(u) {
			t.Fatal("ambiguous media location accepted")
		}
	}
}

func TestErrorRedactionAndClassification(t *testing.T) {
	for err, want := range map[error]string{
		sdk.ErrDRMProtected: "protected", sdk.ErrDeviceRejected: "restricted", sdk.ErrRateLimited: "retry",
		sdk.ErrChallengeRequired: "restricted", sdk.ErrAuthenticationRequired: "restricted", sdk.ErrAnonymousLimited: "retry",
		sdk.ErrSignatureRejected: "restricted", sdk.ErrTransport: "retry", context.DeadlineExceeded: "retry",
		errExtraRequest: "retry", &sdk.APIError{HTTPStatus: 429}: "retry",
		&sdk.APIError{HTTPStatus: 403}: "restricted", &sdk.APIError{HTTPStatus: 401}: "restricted",
		&sdk.APIError{HTTPStatus: 404}: "unavailable", &sdk.APIError{HTTPStatus: 503}: "retry",
		errors.New("private-session-details"): "unavailable",
	} {
		f := sample()
		f.playErr = err
		resp := handle(context.Background(), f, play)
		raw, _ := json.Marshal(resp)
		if string(raw) != `{"status":"error","error":"`+want+`"}` || f.plays != 1 {
			t.Errorf("unexpected response %s", raw)
		}
	}
}

type countTransport struct{ calls, status int }

func (t *countTransport) Do(context.Context, *sdk.Request) (*sdk.Response, error) {
	t.calls++
	return &sdk.Response{StatusCode: t.status}, nil
}

func TestSDKCannotRetryOrRotate(t *testing.T) {
	opt := options()
	if opt.DeviceResets == nil || *opt.DeviceResets != 0 || opt.RetryAttempts != 1 {
		t.Fatal("unexpected SDK retries")
	}
	for status, want := range map[int]string{
		200: "retry", 204: "retry", 404: "unavailable", 405: "unavailable",
		401: "restricted", 403: "restricted", 429: "retry", 503: "retry",
	} {
		base := &countTransport{status: status}
		tr := onceTransport{transport: base}
		_, _ = tr.Do(context.Background(), &sdk.Request{})
		_, err := tr.Do(context.Background(), &sdk.Request{})
		if !tr.blocked || base.calls != 1 || !errors.Is(err, errExtraRequest) {
			t.Fatal("extra network request escaped")
		}
		if got := sdkFailure(tr.result(sdk.ErrTransport)); got.Error != want {
			t.Fatalf("first HTTP status %d classified as %q, want %q", status, got.Error, want)
		}
		if !errors.Is(tr.result(sdk.ErrDRMProtected), sdk.ErrDRMProtected) ||
			!errors.Is(tr.result(sdk.ErrAuthenticationRequired), sdk.ErrAuthenticationRequired) {
			t.Fatal("lost an explicit protection or login error")
		}
	}
}

func TestEmptyCatalogueDoesNotClaimPermissionDenial(t *testing.T) {
	for _, err := range []error{sdk.ErrAnonymousLimited, sdk.ErrRateLimited, errExtraRequest} {
		f := sample()
		f.catErr = err
		got := handle(context.Background(), f, play)
		if got.Error != "retry" || f.catalogues != 1 || f.plays != 0 {
			t.Fatal("empty catalogue must not trigger playback")
		}
	}
}

func TestInvalidProtocolDoesNotCreateProfile(t *testing.T) {
	profile := filepath.Join(t.TempDir(), "guest.json")
	for _, bad := range []string{"", "{}", `{"op":"catalogue","series_id":7000000000000000001}`, `{"op":"play"} {}`, strings.Repeat(" ", 4097)} {
		if run(nil, strings.NewReader(bad), profile).Status != "error" {
			t.Fatal("unexpected success")
		}
	}
	if _, err := os.Stat(profile); !errors.Is(err, os.ErrNotExist) {
		t.Fatal("profile should not have been created")
	}
}
