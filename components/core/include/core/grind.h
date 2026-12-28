// Mahlgrad-Empfehlung: vergleicht die letzten Bezuege einer Bohne mit ihrer Zielzeit und lernt dabei,
// wie stark die Muehle auf eine Verstellung reagiert.
//
// Modell: ln(Zeit bis zum Zielgewicht) aendert sich gleichmaessig mit dem Mahlgrad. Die Steigung gehoert zur
// Muehle und wird ueber alle Bohnen gelernt, die Lage gehoert zur Bohne und kommt aus ihren letzten Bezuegen.
#pragma once

#include "core/types.h"

#include <cstddef>

namespace silvia {

enum class GrindHint : uint8_t {
    None,      // kein brauchbarer Bezug mit dieser Bohne
    Check,     // Mahlgrad seit dem letzten Bezug verstellt: erst ein Bezug zeigt, ob es passt
    Fits,
    Finer,
    Coarser
};

struct GrindAdvice {
    GrindHint hint = GrindHint::None;
    float seconds = 0;    // erwartete Extraktionszeit beim jetzigen Mahlgrad, 0 = unbekannt; bei Coarser: es kam nichts an
    float grind = 0;      // empfohlener Mahlgrad, 0 = ohne Zahl (nicht eingetragen oder ausserhalb der Skala)
    int shots = 0;        // so viele Bezuege beim jetzigen Mahlgrad stecken darin
};

/// `shots`: Bezuege aller Bohnen, neuester zuerst.
GrindAdvice adviseGrind(const Bean& bean, const Grinder& grinder, const Shot* shots, size_t count);

/// Nach jedem neuen Bezug aufrufen (steht an erster Stelle). true, wenn etwas gelernt wurde.
bool learnGrinder(Grinder& grinder, const Shot* shots, size_t count);

/// Aenderung von ln(Zeit) je Einheit feiner, aus Startannahme und Gelerntem. Immer > 0.
float grindSlope(const Grinder& grinder);

} // namespace silvia
