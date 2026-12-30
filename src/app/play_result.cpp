#include "play_result.h"

#include <cmath>
#include <ctime>

namespace {

std::array<int, 5> judgmentCounts(const PlaySession& session) {
    return {session.count(Judgment::Perfect), session.count(Judgment::Great),
            session.count(Judgment::Good), session.count(Judgment::Bad),
            session.count(Judgment::Miss)};
}

}  // namespace

ScoreRecord makeScoreRecord(const Entry& entry, const PlaySession& session,
                            const RatingTracker& rating, const Mods& mods, int keyCount,
                            int audioOffsetMs, bool failed) {
    ScoreRecord rec;
    rec.mapHash = entry.hash;
    rec.path = entry.path.string();
    rec.playedAt = std::time(nullptr);
    rec.group = mods.scoreGroup();
    rec.keyCount = keyCount;
    rec.lanes = session.lanes();
    rec.mods = mods.displayTags();
    rec.score = session.score();
    rec.accuracy = session.accuracy();
    rec.grade = failed ? "F" : session.grade();
    rec.failed = failed;
    rec.maxCombo = session.maxCombo();
    rec.counts = judgmentCounts(session);
    rec.meanErrMs = session.meanErrorMs();
    rec.errSamples = session.errSamples();
    rec.audioOffsetMs = audioOffsetMs;
    rec.hist = session.histogram();
    rec.osuCounts = rating.osuCounts();
    rec.quaverCounts = rating.quaverCounts();
    return rec;
}

ResultScreenData makeResultData(const std::string& title, const PlaySession& session,
                                const RatingEstimate& rating, const Mods& mods,
                                int audioOffsetMs, bool failed) {
    ResultScreenData rd;
    rd.title = title;
    rd.grade = failed ? "F" : session.grade();
    rd.accuracy = session.accuracy();
    rd.score = session.score();
    rd.maxCombo = session.maxCombo();
    rd.rating = rating;
    rd.mods = mods.label();
    rd.counts = judgmentCounts(session);
    rd.hist = session.histogram();
    rd.errSamples = session.errSamples();
    rd.meanErrMs = session.meanErrorMs();
    rd.suggestedOffsetMs = audioOffsetMs - (int)std::lround(rd.meanErrMs);
    return rd;
}
