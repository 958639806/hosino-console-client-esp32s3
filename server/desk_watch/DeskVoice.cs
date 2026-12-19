// Local text to 16 kHz mono PCM. Input and output use private, anonymous pipes.
// This program has no audio device output, file, URL or command-line input.
using System;
using System.IO;
using System.Text;
using System.Speech.AudioFormat;
using System.Speech.Synthesis;

sealed class DeskVoice {
    private const int ByteLimit = 960000;

    static int Main() {
        try {
            var buf = new byte[513];
            int size = 0;
            using (var input = Console.OpenStandardInput()) {
                while (size < buf.Length) {
                    int count = input.Read(buf, size, buf.Length - size);
                    if (count == 0) break;
                    size += count;
                }
            }
            if (size == 0 || size > 512) return 2;
            string text = new UTF8Encoding(false, true).GetString(buf, 0, size);
            if (String.IsNullOrWhiteSpace(text) || text.Contains("\0")) return 2;

            using (var speech = new SpeechSynthesizer())
            using (var pcm = new MemoryStream()) {
                string voice = null;
                foreach (var candidate in speech.GetInstalledVoices()) {
                    if (!candidate.Enabled) continue;
                    var info = candidate.VoiceInfo;
                    if (info.Culture == null || info.Culture.TwoLetterISOLanguageName != "zh") continue;
                    voice = info.Name;
                    if (info.Culture.Name == "zh-CN") break;
                }
                if (voice == null) return 3;
                speech.SelectVoice(voice);
                var format = new SpeechAudioFormatInfo(16000, AudioBitsPerSample.Sixteen,
                                                      AudioChannel.Mono);
                speech.SetOutputToAudioStream(pcm, format);
                speech.Speak(text); // Plain text only. Never use SpeakSsml.
                speech.SetOutputToNull();
                if (pcm.Length < 2 || pcm.Length > ByteLimit || pcm.Length % 2 != 0) return 4;
                using (var sink = Console.OpenStandardOutput()) pcm.WriteTo(sink);
            }
            return 0;
        } catch {
            // No user-provided content, voice details or exception text in logs.
            return 5;
        }
    }
}
