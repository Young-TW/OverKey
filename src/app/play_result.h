#ifndef APP_PLAY_RESULT_H
#define APP_PLAY_RESULT_H

#include "entry.h"
#include "mods.h"
#include "play.h"
#include "rating_tracker.h"
#include "result_screen.h"
#include "scores.h"

// 剛打完的一場 → 成績紀錄（不含重播檔名）
ScoreRecord makeScoreRecord(const Entry& entry, const PlaySession& session,
                            const RatingTracker& rating, const Mods& mods, int keyCount,
                            int audioOffsetMs, bool failed);

// 剛打完的一場 → 結算畫面資料（不含頁尾訊息）
ResultScreenData makeResultData(const std::string& title, const PlaySession& session,
                                const RatingEstimate& rating, const Mods& mods,
                                int audioOffsetMs, bool failed);

#endif
