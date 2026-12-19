// Command hongguo-mobile handles one request from the Python bridge.
// SDK models, profiles and errors stay private. Only a successful play
// request can return a single clear MP4 URL through the private pipe.
package main

import (
	"context"
	_ "embed"
	"encoding/json"
	"errors"
	"io"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"runtime/debug"
	"sort"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/beilunyang/openhongguo/adapters"
	"github.com/beilunyang/openhongguo/adapters/httptransport"
	"github.com/beilunyang/openhongguo/sdk"
	"github.com/beilunyang/openhongguo/sdk/model"
)

const (
	maxEpisodes = 4096
	// Keep the raw upstream seconds in the reply. The Python bridge reapplies
	// the same margin after the subprocess returns, without subtracting twice.
	expiryMargin   = 10
	maxUnixSeconds = 253402300799 // Last second of year 9999. Reject millisecond stamps.
)

//go:embed LICENSE.openhongguo.txt
var sdkLicense string

//go:embed LICENSE.go.txt
var goLicense string

var idPattern = regexp.MustCompile("^[1-9][0-9]{18}$")
var mediaHost = regexp.MustCompile("^([a-z0-9][a-z0-9-]{0,62}\\.)+(qznovelvod|fqnovelvod|douyinvod)\\.com$")

type request struct {
	Op        string `json:"op"`
	SeriesID  string `json:"series_id"`
	EpisodeID string `json:"episode_id"`
	Number    int    `json:"number"`
}

type episode struct {
	Number    int    `json:"number"`
	EpisodeID string `json:"episode_id"`
	Playable  bool   `json:"playable"`
}

type response struct {
	Status    string    `json:"status"`
	Error     string    `json:"error,omitempty"`
	API       int       `json:"api,omitempty"`
	SeriesID  string    `json:"series_id,omitempty"`
	Total     int       `json:"total,omitempty"`
	Title     string    `json:"title,omitempty"`
	Items     []episode `json:"items,omitempty"`
	EpisodeID string    `json:"episode_id,omitempty"`
	Number    int       `json:"number,omitempty"`
	URL       string    `json:"url,omitempty"`
	Encrypted *bool     `json:"encrypted,omitempty"`
	ExpiresAt int64     `json:"expires_at,omitempty"`
}

func failure(reason string) response { return response{Status: "error", Error: reason} }

func sdkFailure(err error) response {
	switch {
	case errors.Is(err, sdk.ErrDRMProtected):
		return failure("protected")
	case errors.Is(err, sdk.ErrAuthenticationRequired), errors.Is(err, sdk.ErrDeviceRejected),
		errors.Is(err, sdk.ErrSignatureRejected), errors.Is(err, sdk.ErrChallengeRequired):
		return failure("restricted")
	case errors.Is(err, errExtraRequest), errors.Is(err, sdk.ErrAnonymousLimited),
		errors.Is(err, context.DeadlineExceeded), sdk.Retryable(err):
		return failure("retry")
	default:
		return failure("unavailable")
	}
}

// The SDK can retry an empty playback response and try an older route even
// with general retries disabled. Do not send those extra requests.
var errExtraRequest = errors.New("local playback request limit")

type onceTransport struct {
	transport sdk.Transport
	sent      bool
	blocked   bool
	status    int
}

func (t *onceTransport) Do(ctx context.Context, req *sdk.Request) (*sdk.Response, error) {
	if t.sent {
		t.blocked = true
		return nil, errExtraRequest
	}
	t.sent = true
	resp, err := t.transport.Do(ctx, req)
	if resp != nil {
		t.status = resp.StatusCode
	}
	return resp, err
}

// The SDK wraps a locally blocked request as a transport failure. Preserve
// an actual HTTP error from the first response (e.g. 404/405). An empty
// successful response supplies no evidence about permission or protection.
func (t *onceTransport) result(err error) error {
	if !t.blocked || (err != nil && !errors.Is(err, sdk.ErrTransport) && !errors.Is(err, errExtraRequest)) {
		return err
	}
	if t.status >= 400 {
		return &sdk.APIError{HTTPStatus: t.status}
	}
	return errExtraRequest
}

func options() sdk.Options { return sdk.Options{DeviceResets: sdk.Int(0), RetryAttempts: 1} }

type reader interface {
	GetSeriesBatch(context.Context, []string) ([]model.SeriesDetail, error)
	ResolvePlayback(context.Context, string, sdk.PlaybackOptions) (*model.Playback, error)
}

type mobile struct {
	*sdk.Client
	profile string
}

func (m mobile) ResolvePlayback(ctx context.Context, id string, opts sdk.PlaybackOptions) (*model.Playback, error) {
	transport := &onceTransport{transport: httptransport.New()}
	config := options()
	config.Transport = transport
	client, err := adapters.NewClient(m.profile, config)
	if err != nil {
		return nil, err
	}
	pb, err := client.ResolvePlayback(ctx, id, opts)
	return pb, transport.result(err)
}

func catalogue(id string, details []model.SeriesDetail) response {
	if len(details) != 1 || details[0].Series == nil || details[0].Series.ID != id {
		return failure("unavailable")
	}
	s := details[0].Series
	eps := details[0].Episodes
	title := strings.TrimSpace(s.Title)
	if title == "" || utf8.RuneCountInString(title) > 256 || len(eps) == 0 || len(eps) > maxEpisodes || s.EpisodeCount < 0 || s.EpisodeCount > maxEpisodes {
		return failure("unavailable")
	}
	if s.AgeGate != 0 {
		return failure("restricted")
	}
	seen := make(map[string]bool, len(eps))
	numbers := make(map[int]bool, len(eps))
	items := make([]episode, 0, len(eps))
	total := s.EpisodeCount
	for _, e := range eps {
		if e.SeriesID != id || !idPattern.MatchString(e.ID) || e.Number < 1 || e.Number > maxEpisodes ||
			seen[e.ID] || numbers[e.Number] || (s.EpisodeCount > 0 && e.Number > s.EpisodeCount) {
			return failure("unavailable")
		}
		seen[e.ID], numbers[e.Number] = true, true
		items = append(items, episode{e.Number, e.ID, e.Playable && s.PayType == model.PayFree})
		total = max(total, e.Number)
	}
	sort.Slice(items, func(i, j int) bool { return items[i].Number < items[j].Number })
	return response{Status: "ready", SeriesID: id, Title: title, Total: total, Items: items}
}

func clearMP4(raw string) bool {
	if len(raw) > 8192 || strings.ContainsAny(raw, "\\#\r\n\t ") {
		return false
	}
	u, err := url.Parse(raw)
	if err != nil || u.Scheme != "https" || u.User != nil || !mediaHost.MatchString(u.Host) || u.Path == "" {
		return false
	}
	q, err := url.ParseQuery(u.RawQuery)
	if err != nil {
		return false
	}
	path := strings.ToLower(u.Path)
	if strings.HasSuffix(path, ".m3u8") || strings.HasSuffix(path, ".mpd") {
		return false
	}
	mime := q["mime_type"]
	if len(mime) > 0 {
		return len(mime) == 1 && (mime[0] == "video_mp4" || mime[0] == "video/mp4")
	}
	return strings.HasSuffix(path, ".mp4")
}

func playback(q request, p *model.Playback) response {
	if p == nil || p.EpisodeID != q.EpisodeID {
		return failure("unavailable")
	}
	if p.Protected {
		return failure("protected")
	}
	if p.AudioURL != "" || (p.MediaType != "" && p.MediaType != "video") ||
		(p.ExpiresAt != 0 && (p.ExpiresAt <= time.Now().Unix()+expiryMargin || p.ExpiresAt > maxUnixSeconds)) {
		return failure("unavailable")
	}
	var chosen model.Stream
	allProtected := len(p.Streams) > 0
	for _, s := range p.Streams {
		if s.Protected || s.Encryption != "" {
			continue
		}
		allProtected = false
		if s.HLS || s.Dash || s.Size > 128<<20 || s.Size < 0 {
			continue
		}
		// The SDK's backup belongs to this same representation. Select it
		// only on local validation failure, never after a network denial.
		if !clearMP4(s.URL) {
			if !clearMP4(s.BackupURL) {
				continue
			}
			s.URL = s.BackupURL
		}
		if chosen.URL == "" || (s.Bitrate > 0 && (chosen.Bitrate <= 0 || s.Bitrate < chosen.Bitrate)) {
			chosen = s
		}
	}
	if chosen.URL == "" {
		if allProtected {
			return failure("protected")
		}
		return failure("unavailable")
	}
	return response{Status: "ready", SeriesID: q.SeriesID, EpisodeID: q.EpisodeID,
		Number: q.Number, URL: chosen.URL, Encrypted: new(bool), ExpiresAt: p.ExpiresAt}
}

func handle(ctx context.Context, c reader, q request) response {
	if !idPattern.MatchString(q.SeriesID) ||
		(q.Op != "catalogue" && q.Op != "play") ||
		(q.Op == "catalogue" && (q.EpisodeID != "" || q.Number != 0)) ||
		(q.Op == "play" && (!idPattern.MatchString(q.EpisodeID) || q.Number < 1 || q.Number > maxEpisodes)) {
		return failure("unavailable")
	}
	details, err := c.GetSeriesBatch(ctx, []string{q.SeriesID})
	if err != nil {
		return sdkFailure(err)
	}
	cat := catalogue(q.SeriesID, details)
	if cat.Status != "ready" || q.Op == "catalogue" {
		return cat
	}
	for _, item := range cat.Items {
		if item.Number != q.Number || item.EpisodeID != q.EpisodeID {
			continue
		}
		if !item.Playable {
			return failure("restricted")
		}
		p, err := c.ResolvePlayback(ctx, q.EpisodeID, sdk.PlaybackOptions{})
		if err != nil {
			return sdkFailure(err)
		}
		return playback(q, p)
	}
	return failure("unavailable")
}

func selfTest() response {
	info, ok := debug.ReadBuildInfo()
	if ok {
		for _, dep := range info.Deps {
			if dep.Path == "github.com/beilunyang/openhongguo" && dep.Version == "v0.4.1" && dep.Replace == nil {
				if _, err := adapters.NewClient("unused", options()); err == nil {
					return response{Status: "ready", API: 1}
				}
			}
		}
	}
	return failure("missing_sdk")
}

func run(args []string, input io.Reader, profile string) response {
	if len(args) == 1 && args[0] == "--self-test" {
		return selfTest()
	}
	if len(args) != 0 || !filepath.IsAbs(profile) {
		return failure("unavailable")
	}
	payload, err := io.ReadAll(io.LimitReader(input, 4097))
	if err != nil || len(payload) > 4096 {
		return failure("unavailable")
	}
	var q request
	if json.Unmarshal(payload, &q) != nil {
		return failure("unavailable")
	}
	c, err := adapters.NewClient(profile, options())
	if err != nil {
		return failure("missing_sdk")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
	defer cancel()
	return handle(ctx, mobile{c, profile}, q)
}

func main() {
	if len(os.Args) == 2 && os.Args[1] == "--licenses" {
		_, _ = io.WriteString(os.Stdout, "OpenHongguo v0.4.1\n"+sdkLicense+"\nGo runtime and standard library\n"+goLicense)
		return
	}
	_ = json.NewEncoder(os.Stdout).Encode(run(os.Args[1:], os.Stdin, os.Getenv("HONGGUO_MOBILE_PROFILE")))
}
