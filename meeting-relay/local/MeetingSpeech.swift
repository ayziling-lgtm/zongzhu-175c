import AVFoundation
import Foundation
import Speech

struct SpeechError: LocalizedError {
    var errorDescription: String?

    init(_ message: String) {
        errorDescription = message
    }
}

@main
struct MeetingSpeech {
    static let mandarin = Locale(identifier: "zh-CN")

    static func main() async {
        do {
            try await run(Array(CommandLine.arguments.dropFirst()))
        } catch {
            FileHandle.standardError.write(Data("\(error)\n".utf8))
            exit(EXIT_FAILURE)
        }
    }

    static func run(_ arguments: [String]) async throws {
        guard arguments.count == 1, let argument = arguments.first else {
            throw SpeechError("Usage: meeting-speech --install | /path/to/audio.wav")
        }
        let transcriber = try await mandarinTranscriber()
        if argument == "--install" {
            if let request = try await AssetInventory.assetInstallationRequest(supporting: [transcriber]) {
                try await request.downloadAndInstall()
            }
            print("SpeechTranscriber Mandarin assets: \(await AssetInventory.status(forModules: [transcriber]))")
            return
        }
        let status = await AssetInventory.status(forModules: [transcriber])
        guard status == .installed else {
            throw SpeechError("SpeechTranscriber Mandarin assets: \(status). Run --install before transcription.")
        }
        let audioFile = try AVAudioFile(forReading: URL(fileURLWithPath: argument))
        let analyzer = try await SpeechAnalyzer(inputAudioFile: audioFile, modules: [transcriber], finishAfterFile: true)
        var result = ""
        for try await transcription in transcriber.results where transcription.isFinal {
            result += String(transcription.text.characters)
        }
        withExtendedLifetime(analyzer) {}
        print(result.trimmingCharacters(in: .whitespacesAndNewlines))
    }

    static func mandarinTranscriber() async throws -> SpeechTranscriber {
        guard SpeechTranscriber.isAvailable else {
            throw SpeechError("SpeechTranscriber is unavailable on this Mac.")
        }
        guard let locale = await SpeechTranscriber.supportedLocale(equivalentTo: mandarin) else {
            throw SpeechError("SpeechTranscriber has no Simplified Chinese model for this Mac.")
        }
        return SpeechTranscriber(locale: locale, preset: .transcription)
    }
}
