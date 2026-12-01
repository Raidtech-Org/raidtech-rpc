# raidtech-rpc

Rich Presence Discord **côté serveur** pour Jellyfin : ce que regarde un utilisateur s'affiche sur
son profil Discord sans aucun programme sur son poste, même quand Discord est fermé.

Conçu pour Raidtech Media Server (Jellyfin + plugin TwoFactorAuth/SSO, Authentik avec une source
Discord), mais adaptable.

## Fonctionnement

- Un processus C++ utilise le **Discord Social SDK** (Linux) avec un client par compte lié.
- **Liaison en libre-service** : l'utilisateur ouvre la page, Discord renvoie un code OAuth
  (`prompt=none` : pas d'écran de consentement s'il a déjà accepté via Authentik), le service
  l'échange côté serveur (client confidentiel).
- **Correspondance des comptes** : ID Discord → connexion de la source Discord dans Authentik →
  `uid` Authentik (= `sub` OIDC, mode `hashed_user_id`) → `SsoLinks` du plugin TwoFactorAuth →
  utilisateur Jellyfin. Un compte Discord sans compte Jellyfin lié est refusé.
- **Présence** : sondage de `/Sessions` Jellyfin toutes les 5 s.
  - lecture : type *Watching* (*Listening* pour la musique), titre, `SxxExx · épisode`, affiche,
    barre de progression, petite icône Jellyfin (« Raidtech Media Server ») ;
  - pause : icône pause, pas de barre, compteur du temps écoulé depuis la pause ;
  - arrêt : présence effacée.
- **Révocation** : si le lien Discord disparaît du plugin (vérifié chaque minute) ou d'Authentik
  (toutes les 10 min), la session est fermée et ses jetons supprimés.
- Les jetons sont rafraîchis automatiquement côté serveur.

## Prérequis

- Application Discord avec le **Social SDK** activé et la redirect URI
  `https://<votre-domaine>/oauth/callback` (client **confidentiel**).
- Source Discord Authentik avec les scopes supplémentaires `openid sdk.social_layer_presence`.
- Compte de service Authentik avec un jeton d'intent **API** et un rôle limité à
  `authentik_core.view_user` + `authentik_sources_oauth.view_useroauthsourceconnection`.
- Clé API Jellyfin dédiée.
- Le **Discord Social SDK** (non inclus, non redistribuable) : télécharger
  `DiscordSocialSdk-<version>.zip` depuis le Developer Portal (*Social SDK → Téléchargements*) et
  extraire dans `sdk/linux/` :

  ```
  sdk/linux/include/discordpp.h
  sdk/linux/include/cdiscord.h
  sdk/linux/lib/libdiscord_partner_sdk.so      (depuis lib/release/)
  ```

## Déploiement (Docker Compose / Dockge)

`compose.yaml` construit l'image **directement depuis GitHub** ; seul le SDK est fourni
localement (contexte additionnel `sdk`). Le dossier du stack ne contient donc que :

```
compose.yaml
.env                 (copié depuis .env.example puis complété)
sdk/linux/...        (voir ci-dessus)
```

```sh
docker compose up -d --build
```

Adapter dans `compose.yaml` le chemin du dossier `TwoFactorAuth/users` de Jellyfin (monté en
lecture seule ; seuls `UserId` et `SsoLinks` sont lus).

**Mise à jour** : *Mettre à jour* dans Dockge (ou `docker compose up -d --build`) récupère la
dernière version de `main` et reconstruit l'image.

Build local depuis un clone : `docker buildx build --build-context sdk=sdk/linux -t raidtech-rpc .`

## Pages

| URL | Rôle |
|---|---|
| `/` | page publique : activer le statut, puis mettre en pause / délier |
| `/admin?k=<RPC_ADMIN_KEY>` | état des comptes, refresh, déliaison |
| `/healthz` | sonde de santé |

## Notes

- Le titre de la carte (« Regarde *Nom* ») est toujours le nom de l'application Discord : le SDK
  ne permet pas de le changer.
- Le scope `sdk.social_layer_presence` inclut des droits sur la liste d'amis (écran de
  consentement Discord) ; ce service ne les utilise pas.
- Le support Linux du Social SDK est expérimental côté Discord.
