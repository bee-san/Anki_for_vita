#!/usr/bin/env python3
"""gen_collection.py: scratch collections for engine/rslib's tests, made with the pinned anki
package itself (26.9.3, Anki's own backend), in the test infra's container:

    infra.sh py gen_collection.py --col DIR/collection.anki2 [--notes N] [--reviews-per-card R]
        [--media-mb M] [--media-files K] [--add-tsv FILE] [--seed S]

--notes N            N Basic notes shaped like mined notes: a word, then a definition and an
                     example sentence in HTML (about 300-700 bytes a note)
--reviews-per-card R about R revlog rows for each of a third of the cards (spread over a year)
--media-mb M         M MB of incompressible media in K files (JPEG-like random bytes), each
                     referenced from one note's Back field
--add-tsv FILE       one Basic note per line, FRONT<TAB>BACK
Opens or creates the collection, prints one JSON line of counts and the file's size.
"""
import argparse
import json
import os
import random
import time

from anki.collection import AddNoteRequest, Collection

KANA = "あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゆよらりるれろわをん"
KANJI = "日一国会人年大十二本中長出三同時政事自行社見月分議後前民生連五発間対上部東者党地合市業内相方四定今回新場金員九入選立開手米力学問高代明実円関決子動京全目表戦経通外最言氏現理調体化田当八六約主題下首意法不来作性的要用制治度務強気小七成期公持野協取都和統以機平総加山思家話世受区領多県続進正安設保改数記院女初北午指権心界支第産結百派点教報済書府活原先共得解名交資予川向際査勝面委告軍文反元重近千考判認画海参売利組知案道信策集在件団別物側任引使求所次水半品昨論計死官増係感特情投示変打男基私各始島直両朝革価式確村提運終挙果西勢減台広容必応演電歳住争談能無再位置企真流格有疑口過局少放税検藤町常校料沢裁状工建語球営空職証土与急止送援供可役構木割聞身費付施切由説転食比難防補車優夫研収断井何南石足違消境神番規術護展態導鮮備宅害配副算視条幹独警宮究育席輸訪楽起万着乗店述残想線率病農州武声質念待試族象銀域助労例衛然早張映限親額監環験追審商葉義伝働形景落欧担好退準賞訴辺造英被株頭技低毎医復仕去姿味負閣韓渡失移差衆個門写評課末守若脳極種美岡影命含福蓄"


def rand_text(rng, alphabet, lo, hi):
    return "".join(rng.choice(alphabet) for _ in range(rng.randint(lo, hi)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--col", required=True)
    ap.add_argument("--notes", type=int, default=0)
    ap.add_argument("--reviews-per-card", type=int, default=0)
    ap.add_argument("--media-mb", type=float, default=0)
    ap.add_argument("--media-files", type=int, default=0)
    ap.add_argument("--add-tsv")
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    os.makedirs(os.path.dirname(os.path.abspath(a.col)), exist_ok=True)
    col = Collection(a.col)
    t0 = time.time()
    try:
        basic = col.models.by_name("Basic")
        did = col.decks.id("Mining")
        media_names = []
        if a.media_mb > 0 and a.media_files > 0:
            per = int(a.media_mb * 1_000_000 / a.media_files)
            for i in range(a.media_files):
                name = f"gen_{a.seed}_{i:05d}.jpg"
                path = os.path.join("/tmp", f".gen_{os.getpid()}_{name}")
                with open(path, "wb") as f:
                    f.write(b"\xff\xd8\xff\xe0" + rng.randbytes(max(16, per + rng.randint(-per // 4, per // 4))) + b"\xff\xd9")
                media_names.append(col.media.add_file(path))
                os.unlink(path)
        reqs = []
        for i in range(a.notes):
            n = col.new_note(basic)
            word = rand_text(rng, KANJI, 1, 3) + rand_text(rng, KANA, 0, 3)
            n["Front"] = word
            back = (f"<div class=\"reading\">{rand_text(rng, KANA, 2, 8)}</div>"
                    f"<div class=\"definition\"><ol><li>{' '.join(rand_text(rng, 'abcdefghijklmnopqrstuvwxyz', 2, 9) for _ in range(rng.randint(4, 30)))}</li></ol></div>"
                    f"<div class=\"sentence\">{rand_text(rng, KANA + KANJI, 15, 60).replace(word[:1], '<b>' + word[:1] + '</b>', 1)}</div>")
            if i < len(media_names):
                back += f"<img src=\"{media_names[i]}\">"
            n["Back"] = back
            n.tags = ["generated", f"set{i % 7}"]
            reqs.append(AddNoteRequest(note=n, deck_id=did))
            if len(reqs) == 2000:
                col.add_notes(reqs)
                reqs = []
        if reqs:
            col.add_notes(reqs)
        if a.add_tsv:
            reqs = []
            for line in open(a.add_tsv, encoding="utf-8"):
                if "\t" not in line:
                    continue
                front, back = line.rstrip("\n").split("\t", 1)
                n = col.new_note(basic)
                n["Front"], n["Back"] = front, back
                reqs.append(AddNoteRequest(note=n, deck_id=col.decks.id("Default")))
            col.add_notes(reqs)
        if a.reviews_per_card > 0:
            cids = col.db.list("select id from cards order by id")
            now_ms = int(time.time() * 1000)
            rows = []
            rid = now_ms - 365 * 86400 * 1000
            for cid in cids[::3]:
                for _ in range(a.reviews_per_card):
                    rid += rng.randint(1, 600_000)
                    rows.append((rid, cid, -1, rng.choice((1, 3, 3, 3, 4)), rng.randint(1, 90), rng.randint(0, 60),
                                 2500, rng.randint(2000, 30000), 1))
            col.db.executemany("insert or ignore into revlog (id,cid,usn,ease,ivl,lastIvl,factor,time,type) values (?,?,?,?,?,?,?,?,?)", rows)
            col.db.execute("update cards set type=2, queue=2, ivl=10, due=? where id in (select distinct cid from revlog)", col.sched.today + 5)
        out = {
            "notes": col.db.scalar("select count() from notes"),
            "cards": col.db.scalar("select count() from cards"),
            "revlog": col.db.scalar("select count() from revlog"),
            "media_files": len(os.listdir(col.media.dir())),
            "media_bytes": sum(os.path.getsize(os.path.join(col.media.dir(), f)) for f in os.listdir(col.media.dir())),
            "seconds": round(time.time() - t0, 1),
        }
    finally:
        col.close()
    out["collection_bytes"] = os.path.getsize(a.col)
    print(json.dumps(out))


if __name__ == "__main__":
    main()
