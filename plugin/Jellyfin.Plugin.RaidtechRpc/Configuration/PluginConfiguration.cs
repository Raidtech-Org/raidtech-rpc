using MediaBrowser.Model.Plugins;

namespace Jellyfin.Plugin.RaidtechRpc.Configuration;

public class PluginConfiguration : BasePluginConfiguration
{
    /// <summary>Injecter l'interface (bouton, section du profil, fenêtre de bienvenue).</summary>
    public bool Enabled { get; set; } = true;

    /// <summary>URL du service raidtech-rpc vue depuis le serveur Jellyfin (réseau interne).</summary>
    public string RpcUrl { get; set; } = "http://192.168.1.25:8787";

    /// <summary>Secret partagé avec le service (variable RPC_PLUGIN_SECRET).</summary>
    public string RpcSecret { get; set; } = string.Empty;

    /// <summary>
    /// ID du fournisseur OIDC Discord dans JellyfinSecurity (TwoFactorAuth). Sert à lier Discord à
    /// un compte Jellyfin qui ne l'est pas encore, directement depuis le bouton.
    /// </summary>
    public string OidcProviderId { get; set; } = "connect-with-discord";

    /// <summary>Afficher le bouton flottant en bas à droite.</summary>
    public bool ShowButton { get; set; } = true;

    /// <summary>Proposer la liaison aux utilisateurs non liés (fenêtre de bienvenue).</summary>
    public bool PromptUsers { get; set; } = true;
}
