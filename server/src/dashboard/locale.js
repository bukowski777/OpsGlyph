"use strict";

(() => {
  const STORAGE_KEY = "opsglyph.locale";
  const SUPPORTED = new Set(["en", "fr"]);
  const french = {
    "OpsGlyph console": "Console OpsGlyph",
    "OpsGlyph dashboard": "Tableau de bord OpsGlyph",
    "Give your digital world a pulse.": "Donnez un pouls à votre univers numérique.",
    "Age": "Âge",
    "Peak": "Pic",
    "Layout": "Disposition",
    "Have the display ready for USB setup. Save the token when you pair it. It appears only once.": "Préparez l’écran pour la configuration USB. Enregistrez le jeton lors de l’association. Il ne s’affiche qu’une fois.",
    "To add checks, start OpsGlyph with a LIVE source configuration and approved addresses.": "Pour ajouter des contrôles, démarrez OpsGlyph avec une configuration LIVE et des adresses approuvées.",
    "DEMO replay": "Simulation DEMO",
    "Language": "Langue",
    "Skip to dashboard": "Aller au tableau de bord",
    "Console views": "Vues de la console",
    "Dashboard": "Tableau de bord",
    "Configure dashboard": "Configurer le tableau de bord",
    "Projects": "Projets",
    "Sources": "Sources",
    "Devices": "Appareils",
    "Connecting": "Connexion en cours",
    "Synthetic operations replay": "Simulation synthétique des opérations",
    "Operations dashboard": "Tableau de bord des opérations",
    "Last reading": "Dernière mesure",
    "Waiting for data": "En attente de données",
    "No blocks selected": "Aucun bloc sélectionné",
    "Open Layout to choose what this view shows.": "Ouvrez Disposition pour choisir le contenu de cette vue.",
    "Choose the blocks to show and their order.": "Choisissez les blocs à afficher et leur ordre.",
    "Loading layout": "Chargement de la disposition",
    "Dashboard blocks": "Blocs du tableau de bord",
    "Use the checkboxes to show blocks. Use the arrow buttons to set reading order.": "Utilisez les cases pour afficher les blocs et les flèches pour définir l’ordre de lecture.",
    "Reload saved layout": "Recharger la disposition enregistrée",
    "Discard changes": "Annuler les modifications",
    "Save changes": "Enregistrer les modifications",
    "480 × 320 layout preview": "Aperçu de la disposition 480 × 320",
    "Web preview": "Aperçu web",
    "Dashboard layout preview": "Aperçu de la disposition du tableau de bord",
    "Select at least one block": "Sélectionnez au moins un bloc",
    "Project map": "Carte des projets",
    "Name one to three stable projects, choose a distinct Glyph, and decide which observations are required.": "Nommez un à trois projets stables, choisissez un Glyphe distinct et définissez les observations requises.",
    "Loading projects": "Chargement des projets",
    "Loading project configuration…": "Chargement de la configuration des projets…",
    "Project identity": "Identité des projets",
    "Project Glyphs stay separate from health and severity.": "Les Glyphes de projet restent distincts de la santé et de la sévérité.",
    "Add project": "Ajouter un projet",
    "Source assignments": "Affectations des sources",
    "A source belongs to at most one project. Required sources define complete coverage.": "Une source appartient à un seul projet au maximum. Les sources requises définissent une couverture complète.",
    "Save projects": "Enregistrer les projets",
    "HTTP checks": "Contrôles HTTP",
    "HTTP sources": "Sources HTTP",
    "Monitor operator-approved destinations. Credentials are configured outside this page and are never accepted here.": "Surveillez les destinations approuvées par l’opérateur. Les identifiants sont configurés hors de cette page et ne sont jamais acceptés ici.",
    "Loading sources": "Chargement des sources",
    "Loading source configuration…": "Chargement de la configuration des sources…",
    "Add HTTP source": "Ajouter une source HTTP",
    "Source ID": "ID de la source",
    "Display name": "Nom affiché",
    "Approved address": "Adresse approuvée",
    "Expected status": "Statut attendu",
    "Interval (seconds)": "Intervalle (secondes)",
    "Timeout (seconds)": "Délai d’attente (secondes)",
    "Fast confirmation": "Confirmation accélérée",
    "After the first failure, check again in 5 seconds if the usual interval is longer.": "Après le premier échec, revérifier dans 5 secondes si l’intervalle habituel est plus long.",
    "Response check": "Contrôle de la réponse",
    "HTTP status only": "Statut HTTP seul",
    "HTTP status + JSON text": "Statut HTTP + texte JSON",
    "HTTP status + JSON boolean": "Statut HTTP + booléen JSON",
    "JSON field": "Champ JSON",
    "Expected text": "Texte attendu",
    "Expected value": "Valeur attendue",
    "Exact match on a top-level field. Responses up to 8 KiB. Use non-sensitive values only.": "Comparaison exacte d’un champ à la racine. Réponse limitée à 8 Kio. Utilisez uniquement des valeurs non sensibles.",
    "Enter a field name of up to 64 bytes without control characters.": "Saisissez un nom de champ de 64 octets maximum sans caractère de contrôle.",
    "Enter up to 128 bytes without control characters.": "Saisissez 128 octets maximum sans caractère de contrôle.",
    "Content mismatch": "Valeur JSON différente",
    "JSON unavailable": "JSON non vérifiable",
    "Cancel edit": "Annuler la modification",
    "Add source": "Ajouter la source",
    "Configured checks": "Contrôles configurés",
    "Paired devices": "Appareils associés",
    "Device name": "Nom de l’appareil",
    "Pair device": "Associer l’appareil",
    "Provisioning details": "Détails de provisionnement",
    "Save the device ID and token for USB provisioning. The token is shown once.": "Enregistrez l’ID et le jeton de l’appareil pour le provisionnement USB. Le jeton n’est affiché qu’une fois.",
    "Device ID": "ID de l’appareil",
    "Device token": "Jeton de l’appareil",
    "Hide token": "Masquer le jeton",
    "System health": "Santé du système",
    "Overall health and host resource readings": "Santé globale et mesures des ressources de l’hôte",
    "Fresh sources": "Sources à jour",
    "Freshness for each configured source": "Fraîcheur de chaque source configurée",
    "Web API latency": "Latence de l’API web",
    "Latest reading and genuine snapshot trend": "Dernière mesure et tendance réelle des instantanés",
    "Open incidents": "Incidents ouverts",
    "Current incidents reported by the snapshot": "Incidents actuels signalés par l’instantané",
    "Latest workflow runs on configured branches": "Dernières exécutions sur les branches configurées",
    "No data": "Aucune donnée",
    "No timestamp": "Aucun horodatage",
    "Invalid timestamp": "Horodatage invalide",
    "Healthy": "Sain",
    "Paused": "En pause",
    "Attention": "Attention",
    "disabled": "en pause",
    "Unknown": "Inconnu",
    "Waiting for a snapshot": "En attente d’un instantané",
    "Health will appear with the first snapshot.": "La santé apparaîtra avec le premier instantané.",
    "Not configured": "Non configuré",
    "Overall": "Global",
    "Disk": "Disque",
    "Host metrics unavailable": "Mesures de l’hôte indisponibles",
    "The snapshot does not contain a host target.": "L’instantané ne contient aucune cible hôte.",
    "Waiting for sources": "En attente des sources",
    "Freshness will appear with the first snapshot.": "La fraîcheur apparaîtra avec le premier instantané.",
    "fresh": "à jour",
    "fresh sources": "sources à jour",
    "checked": "vérifiée",
    "last success": "dernier succès",
    "Never": "Jamais",
    "unknown": "inconnu",
    "ok": "saine",
    "warning": "alerte",
    "critical": "critique",
    "unavailable": "indisponible",
    "stale": "obsolète",
    "No sources configured": "Aucune source configurée",
    "The snapshot contains no targets.": "L’instantané ne contient aucune cible.",
    "Check failed": "Échec de la vérification",
    "Earlier report": "Signalement antérieur",
    "Unavailable": "Indisponible",
    "Waiting for Web API": "En attente de l’API web",
    "Latency will appear when an HTTP target is present.": "La latence apparaîtra lorsqu’une cible HTTP sera présente.",
    "milliseconds": "millisecondes",
    "No latency trend": "Aucune tendance de latence",
    "The snapshot contains no sparkline samples.": "L’instantané ne contient aucun échantillon de tendance.",
    "open": "ouvert",
    "Waiting for incidents": "En attente des incidents",
    "Incident state will appear with the first snapshot.": "L’état des incidents apparaîtra avec le premier instantané.",
    "open incident": "incident ouvert",
    "open incidents": "incidents ouverts",
    "No open incidents": "Aucun incident ouvert",
    "This snapshot contains no incident reports.": "Cet instantané ne contient aucun signalement d’incident.",
    "open at last reading": "en cours au dernier relevé",
    "Current incident state unknown": "État actuel des incidents inconnu",
    "No GitHub sources configured": "Aucune source GitHub configurée",
    "Configure a repository and branch to show the latest run.": "Configurez un dépôt et une branche pour afficher la dernière exécution.",
    "No run reported": "Aucune exécution signalée",
    "Checking GitHub": "Vérification de GitHub",
    "Rate limited": "Limite de débit atteinte",
    "GitHub unavailable": "GitHub indisponible",
    "No current result": "Aucun résultat actuel",
    "No branch data": "Aucune donnée de branche",
    "View run on GitHub": "Voir l’exécution sur GitHub",
    "Unsaved changes": "Modifications non enregistrées",
    "Saved layout": "Disposition enregistrée",
    "Layout unavailable": "Disposition indisponible",
    "Saving changes": "Enregistrement des modifications",
    "Newer layout found": "Disposition plus récente trouvée",
    "Show": "Afficher",
    "Move": "Déplacer",
    "up": "vers le haut",
    "down": "vers le bas",
    "Saved layout reloaded. Your unsaved choices are preserved.": "Disposition enregistrée rechargée. Vos choix non enregistrés sont conservés.",
    "Save protection is unavailable. Reload the page before trying again.": "La protection d’enregistrement est indisponible. Rechargez la page avant de réessayer.",
    "Saving changes…": "Enregistrement des modifications…",
    "This layout is too large to save.": "Cette disposition est trop volumineuse pour être enregistrée.",
    "A newer saved layout exists. Reload it, then save your preserved choices.": "Une disposition enregistrée plus récente existe. Rechargez-la, puis enregistrez vos choix conservés.",
    "This layout is invalid. Select at least one unique dashboard block.": "Cette disposition est invalide. Sélectionnez au moins un bloc unique.",
    "Changes saved.": "Modifications enregistrées.",
    "Unsaved changes discarded.": "Modifications non enregistrées annulées.",
    "Configured sources": "Sources configurées",
    "Live monitoring": "Surveillance en direct",
    "Update failed · last good reading": "Échec de la mise à jour · dernière mesure valide",
    "Snapshot unavailable": "Instantané indisponible",
    "No snapshot received": "Aucun instantané reçu",
    "Configure dashboard · OpsGlyph": "Configurer le tableau de bord · OpsGlyph",
    "Projects · OpsGlyph": "Projets · OpsGlyph",
    "HTTP sources · OpsGlyph": "Sources HTTP · OpsGlyph",
    "Paired devices · OpsGlyph": "Appareils associés · OpsGlyph",
    "Project": "Projet",
    "Remove": "Supprimer",
    "Project ID": "ID du projet",
    "Glyph": "Glyphe",
    "No sources are configured yet.": "Aucune source n’est encore configurée.",
    "Not assigned": "Non affectée",
    "Coverage": "Couverture",
    "Required": "Requise",
    "Optional": "Facultative",
    "Reload latest": "Recharger la dernière version",
    "Project configuration loaded.": "Configuration des projets chargée.",
    "Use one to three unique project IDs, names, and Glyphs.": "Utilisez un à trois ID, noms et Glyphes de projet uniques.",
    "Saving projects…": "Enregistrement des projets…",
    "A newer project map was saved. Your changes are still here. Reload latest to replace them.": "Une carte de projets plus récente a été enregistrée. Vos modifications sont conservées. Rechargez la dernière version pour les remplacer.",
    "The project map or source assignments are invalid.": "La carte de projets ou les affectations de sources sont invalides.",
    "Projects saved.": "Projets enregistrés.",
    "Latest project configuration loaded.": "Dernière configuration des projets chargée.",
    "Unsaved project changes discarded.": "Modifications de projets non enregistrées annulées.",
    "Changes apply immediately to live monitoring. Only bootstrap-approved socket addresses are available.": "Les modifications s’appliquent immédiatement à la surveillance en direct. Seules les adresses de socket approuvées au démarrage sont disponibles.",
    "HTTP source management is LIVE-only. DEMO remains an offline fixture replay.": "La gestion des sources HTTP est réservée au mode LIVE. DEMO reste une simulation hors ligne.",
    "No HTTP sources configured.": "Aucune source HTTP configurée.",
    "No live sources in DEMO mode.": "Aucune source en direct en mode DEMO.",
    "Test": "Tester",
    "Edit": "Modifier",
    "Confirm remove": "Confirmer la suppression",
    "Save source": "Enregistrer la source",
    "Source configuration applied.": "Configuration de la source appliquée.",
    "Removing source…": "Suppression de la source…",
    "Source removed.": "Source supprimée.",
    "Testing…": "Test en cours…",
    "Test failed.": "Échec du test.",
    "Edit cancelled.": "Modification annulée.",
    "Device list unavailable.": "Liste des appareils indisponible.",
    "No devices paired.": "Aucun appareil associé.",
    "Revoke": "Révoquer",
    "Confirm revoke": "Confirmer la révocation",
    "Pairing device…": "Association de l’appareil…",
    "Revoking device…": "Révocation de l’appareil…",
    "The device limit was reached.": "La limite d’appareils a été atteinte.",
    "The change was rejected.": "La modification a été refusée.",
    "Device paired.": "Appareil associé.",
    "Device revoked.": "Appareil révoqué.",
    "Layout could not be loaded.": "Impossible de charger la disposition.",
    "Changes were not saved.": "Les modifications n’ont pas été enregistrées.",
    "Projects were not saved.": "Les projets n’ont pas été enregistrés.",
    "Projects unavailable.": "Projets indisponibles.",
    "Saving source…": "Enregistrement de la source…",
    "Adding source…": "Ajout de la source…",
    "The destination is invalid or not operator-approved.": "La destination est invalide ou non approuvée par l’opérateur.",
    "Change returned": "La modification a renvoyé",
    "Source change not confirmed.": "Modification de la source non confirmée.",
    "Changes saved. Reload the page to refresh the source list.": "Modifications enregistrées. Rechargez la page pour actualiser la liste des sources.",
    "Remove returned": "La suppression a renvoyé",
    "Source removal not confirmed.": "Suppression de la source non confirmée.",
    "Test returned": "Le test a renvoyé",
    "Sources unavailable.": "Sources indisponibles.",
    "healthy": "saine",
    "failed": "en échec",
    "Layout request returned": "La requête de disposition a renvoyé",
    "Layout response is invalid": "La réponse de disposition est invalide",
    "Save returned": "L’enregistrement a renvoyé",
    "Saved layout response is invalid": "La réponse de disposition enregistrée est invalide",
    "Snapshot returned": "La requête d’instantané a renvoyé",
    "Snapshot is not a supported v1 document": "L’instantané n’est pas un document v1 pris en charge",
    "Project list returned": "La liste des projets a renvoyé",
    "Project list is invalid": "La liste des projets est invalide",
    "Source list returned": "La liste des sources a renvoyé",
    "Source list is invalid": "La liste des sources est invalide"
  };

  const staticText = [];
  const staticAttributes = [];
  let locale = "en";
  try {
    const saved = window.localStorage.getItem(STORAGE_KEY);
    if (SUPPORTED.has(saved)) locale = saved;
  } catch (_) {
    // Storage can be disabled; English remains the deterministic default.
  }

  function t(message, values = {}) {
    let translated = locale === "fr" && Object.hasOwn(french, message) ? french[message] : message;
    for (const [key, value] of Object.entries(values)) {
      translated = translated.replaceAll(`{${key}}`, String(value));
    }
    return translated;
  }

  function captureStaticTranslations() {
    const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
    let node;
    while ((node = walker.nextNode())) {
      if (!node.textContent.trim()) continue;
      staticText.push({ node, original: node.textContent });
    }
    for (const element of document.querySelectorAll("[aria-label], [title]")) {
      staticAttributes.push({
        element,
        ariaLabel: element.getAttribute("aria-label"),
        title: element.getAttribute("title"),
      });
    }
  }

  function applyStaticTranslations() {
    document.documentElement.lang = locale;
    for (const { node, original } of staticText) {
      if (!node.isConnected) continue;
      const leading = original.match(/^\s*/)[0];
      const trailing = original.match(/\s*$/)[0];
      node.textContent = `${leading}${t(original.trim())}${trailing}`;
    }
    for (const { element, ariaLabel, title } of staticAttributes) {
      if (!element.isConnected) continue;
      if (ariaLabel !== null) element.setAttribute("aria-label", t(ariaLabel));
      if (title !== null) element.setAttribute("title", t(title));
    }
    document.querySelectorAll("[data-locale]").forEach((button) => {
      const selected = button.dataset.locale === locale;
      button.setAttribute("aria-pressed", String(selected));
    });
  }

  function setLocale(next) {
    if (!SUPPORTED.has(next) || next === locale) return;
    locale = next;
    try {
      window.localStorage.setItem(STORAGE_KEY, locale);
    } catch (_) {
      // The active tab still changes language when storage is disabled.
    }
    applyStaticTranslations();
    window.dispatchEvent(new CustomEvent("opsglyph:localechange", { detail: { locale } }));
  }

  function formatDate(value, options) {
    return new Intl.DateTimeFormat(locale === "fr" ? "fr-FR" : "en", options).format(value);
  }

  window.opsGlyphI18n = {
    t,
    formatDate,
    get locale() { return locale; },
  };
  document.querySelectorAll("[data-locale]").forEach((button) => {
    button.addEventListener("click", () => setLocale(button.dataset.locale));
  });
  captureStaticTranslations();
  applyStaticTranslations();
})();
