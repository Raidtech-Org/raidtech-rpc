using Jellyfin.Plugin.RaidtechRpc.Configuration;
using MediaBrowser.Common.Configuration;
using MediaBrowser.Common.Plugins;
using MediaBrowser.Model.Plugins;
using MediaBrowser.Model.Serialization;

namespace Jellyfin.Plugin.RaidtechRpc;

/// <summary>
/// Raidtech RPC : bouton Discord dans Jellyfin, liaison depuis le profil et invitation à la
/// première connexion. Le statut Discord lui-même est géré par le service raidtech-rpc.
/// </summary>
public class Plugin : BasePlugin<PluginConfiguration>, IHasWebPages
{
    public Plugin(IApplicationPaths applicationPaths, IXmlSerializer xmlSerializer)
        : base(applicationPaths, xmlSerializer)
    {
        Instance = this;
    }

    public static Plugin? Instance { get; private set; }

    public override string Name => "Raidtech RPC";

    public override Guid Id => Guid.Parse("fadaa534-4819-4e50-8f46-d97a11a6cffc");

    public override string Description =>
        "Affiche ce que les utilisateurs regardent sur leur profil Discord (via le service raidtech-rpc).";

    public IEnumerable<PluginPageInfo> GetPages()
    {
        yield return new PluginPageInfo
        {
            Name = Name,
            EmbeddedResourcePath = GetType().Namespace + ".Configuration.configPage.html",
        };
    }
}
