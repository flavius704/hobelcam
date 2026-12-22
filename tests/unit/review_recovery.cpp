// SPDX-License-Identifier: EUPL-1.2
#include "doc/session.h"
#include "doc_samples.h"
#include <cstdio>

int main() {
    using namespace hobel::doc;
    using namespace hobel::test;
    Registry registry;
    Command c;
    c.name = QStringLiteral("test.make");
    c.summary = QStringLiteral("Add a square.");
    c.effect = Command::Effect::Modifies;
    c.run = [](CommandContext& ctx, const Arguments&) -> Result<QJsonObject> {
        auto id = ctx.newId(IdKind::Object);
        if (!id)
            return id.error();
        if (!insertObject(ctx.project(), QStringLiteral("l1"), 0, square(id.value(), 0, 0)))
            return Error{};
        return QJsonObject{};
    };
    if (!registry.add(std::move(c)))
        return 2;
    int failed = 0;
    const auto check = [&](bool ok, const char* label) {
        if (!ok) {
            ++failed;
            std::puts(label);
        }
    };
    const auto create = [](Session& s) {
        return s.run(QStringLiteral("test.make"), {}, Author::Cli);
    };
    Session live(registry, emptyProject());
    if (!create(live) || !live.lastCommit())
        return 2;
    const auto step = *live.lastCommit();
    Session recovered(registry, emptyProject());
    if (!recovered.replay(step))
        return 2;
    Commit undo{Commit::Kind::Undo, {}, {}, 2, step.next};
    auto stale = undo;
    stale.next = emptyProject().next;
    const auto before = recovered.version();
    check(!recovered.replay(stale) && recovered.version() == before && recovered.revision() == 1,
          "undo accepted a stale counter");
    if (recovered.revision() == 2) {
        check(create(recovered) && !findObject(recovered.project(), QStringLiteral("v1")),
              "creation reused the undone id v1");
    }
    Session replica(registry, emptyProject());
    if (!replica.replay(step) || !replica.replay(undo))
        return 2;
    // A forged step after undo need not lower the counter to reuse an id.
    Session forked(registry, emptyProject());
    if (!forked.replay(step) || !forked.replay(undo))
        return 2;
    auto reuse = step;
    reuse.revision = 3;
    const auto cursor = forked.version();
    auto refused = forked.replay(reuse);
    check(!refused && refused.error().code == "journal_mismatch" && forked.version() == cursor &&
              forked.canRedo() && forked.revision() == 2,
          "step reused v1 after undo with next.object still 2");
    const Commit redo{Commit::Kind::Redo, {}, {}, 3, step.next};
    check(forked.replay(redo) && findObject(forked.project(), "v1").has_value() &&
              forked.revision() == 3 && !forked.canRedo(),
          "valid redo lost after a refused create");
    check(create(forked) && findObject(forked.project(), "v2").has_value(),
          "next create did not allocate v2");
    Session invalid(registry, emptyProject());
    auto high = step;
    high.next.object = high.delta.next.object = kLastIdNumber + 1;
    check(!invalid.replay(high) && invalid.revision() == 0,
          "counter beyond the format limit accepted");
    auto badHistory = replica.history();
    badHistory.versions[0] = std::make_shared<const Project>(emptyProject());
    check(!historyProblems(badHistory).empty(),
          "checkpoint accepted a current counter behind redo");
    auto badStep = step;
    badStep.next.object = badStep.delta.next.object = 1;
    Session fresh(registry, emptyProject());
    check(!fresh.replay(badStep) && fresh.revision() == 0,
          "step accepted an id at its next counter");
    auto p = emptyProject();
    p.next.object = kLastIdNumber;
    auto penultimate = p;
    --penultimate.next.object;
    Session issuing(registry, penultimate);
    Session reading(registry, penultimate);
    check(create(issuing) && issuing.lastCommit() && reading.replay(*issuing.lastCommit()) &&
              reading.project().next.object == kLastIdNumber && !create(reading),
          "could not allocate and replay the final usable id");
    Session last(registry, p);
    const auto r = create(last);
    check(!r || last.project().next.object <= kLastIdNumber,
          "next counter exceeds the proposed file limit");
    std::printf("%d failures\n", failed);
    return failed != 0;
}
