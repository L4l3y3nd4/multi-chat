# Changelog

Each `## <version>` section becomes the description of that release, and the plugin's updater shows
its items before installing (the Spanish ones when OBS is in Spanish, the English ones otherwise).

## 2.6.0.5

### Español

- **Controles de voz en el panel:** con la voz encendida, tres botones arriba del chat: repetir el último mensaje leído, saltar el que se está leyendo y parar la voz vaciando la cola. Con clic derecho en cualquier mensaje, «Leer en voz alta».

### English

- **Voice controls in the dock:** with the voice on, three buttons above the chat: read the last message again, skip the one being read, and stop the voice emptying the queue. Right-click any message for "Read aloud".

## 2.6.0.4

### Español

- **Ir al último mensaje:** al subir en el chat del panel aparece siempre el botón «↓ Ir al último» (o «↓ N nuevos» si llegaron mensajes) para volver abajo de un clic. La tecla Fin también lo hace.

### English

- **Jump to the latest message:** scrolling up in the dock chat always shows a "↓ Latest" button (or "↓ N new" when messages arrived) to go back down in one click. The End key does it too.

## 2.6.0.3

### Español

- **Contador de espectadores:** los de TikTok ya no desaparecen cuando TikTok bloquea un momento la consulta; además se cuentan en tiempo real desde la conexión del directo.
- **Twitch, más avisos:** nivel de la suscripción (Prime, Tier 2, Tier 3), quien sigue con una suscripción regalada o pasa de Prime a pago, quien devuelve el favor de un regalo, insignias de bits, rachas de directos vistos, donaciones benéficas y, con el permiso channel:read:hype_train en el token, el inicio y el final del Hype Train.

### English

- **Viewer count:** TikTok viewers no longer vanish when TikTok briefly blocks the lookup; they are also counted in real time from the live connection.
- **Twitch, more alerts:** sub tier (Prime, Tier 2, Tier 3), gift-sub and Prime upgrades, pay-it-forward, bits badges, watch streaks, charity donations and, with channel:read:hype_train in the token, Hype Train start and end.

## 2.6.0.2

### Español

- **Voces de StreamElements:** en Configuración → Voz se pueden elegir las voces de StreamElements (Enrique, Conchita, Lucía, Miguel, Penélope, Mia, Brian…). Piden el JWT Token de StreamElements, del que solo se guarda la clave de voz. Si StreamElements no responde, se lee con la voz del sistema.

### English

- **StreamElements voices:** Settings → Voice can use the StreamElements voices (Enrique, Conchita, Lucía, Miguel, Penélope, Mia, Brian…). They need the StreamElements JWT Token, of which only the voice key is saved. If StreamElements does not answer, the system voice reads instead.

## 2.6.0.1

### Español

- **Twitch, chat y moderación desde el panel:** caja para escribir en el chat (y comandos /ban, /timeout, /unban) y, con clic derecho en un mensaje de Twitch, Moderar: responder, borrar el mensaje, silenciar 1 min, 10 min, 1 h o 1 día, banear (con confirmación) y desbanear. El token necesita user:write:chat, moderator:manage:banned_users y moderator:manage:chat_messages.
- Incluye las novedades de la versión 2.6.0 del plugin original.

### English

- **Twitch chat and moderation from the dock:** a box to write in the chat (and /ban, /timeout, /unban commands) and, right-clicking a Twitch message, Moderate: reply, delete the message, time out for 1 min, 10 min, 1 h or 1 day, ban (with confirmation) and unban. The token needs user:write:chat, moderator:manage:banned_users and moderator:manage:chat_messages.
- Includes what is new in version 2.6.0 of the original plugin.

## 2.6.0

### Español

- **Nuevo:** foto de perfil de quien escribe, en la fuente de chat, en el chat destacado y en el dock. Se activa con la casilla «Foto de perfil de quien escribe» (en «Logos e insignias» de cada fuente, y en el engranaje del dock). Funciona con Twitch, Kick, YouTube, TikTok y Starvios.
- **Nuevo:** puedes acomodar la foto en cada fuente: a la izquierda, a la derecha o arriba del mensaje; en cuatro tamaños; y en círculo, cuadrada redondeada o cuadrada.
- **Nuevo:** estilo «Etiqueta» para el chat y el destacado: la foto grande, el nombre en una etiqueta clara y el mensaje en una barra del color que elijas.

### English

- **New:** profile picture of who writes, in the chat source, the featured chat and the dock. Turn it on with the "Profile picture of who writes" checkbox (under "Logos and badges" in each source, and in the dock's gear menu). Works with Twitch, Kick, YouTube, TikTok and Starvios.
- **New:** you can arrange the picture in each source: left, right or above the message; four sizes; circle, rounded square or square.
- **New:** "Name tag" style for the chat and the featured chat: a large picture, the name in a light tag and the message in a bar of the color you choose.

## 2.5.9

### Español

- **Mejora:** cuando una suscripción o donación trae comentario, la voz lee solo el comentario («Ana dice: …») y ya no el aviso de la plataforma («subscribed with Prime. They've subscribed for 3 months…»). El aviso se sigue leyendo cuando viene sin comentario.

### English

- **Improved:** when a subscription or donation comes with a comment, the voice reads only the comment ("Ana says: …") and no longer the platform notice ("subscribed with Prime. They've subscribed for 3 months…"). The notice is still read when it comes without a comment.

## 2.5.8

### Español

- **Mejora:** en el dock, los GIF del chat de Twitch ahora se ven grandes y animados, en vez de una miniatura quieta.

### English

- **Improved:** in the dock, Twitch chat GIFs now show large and animated, instead of a small still image.

## 2.5.7

### Español

- **Nuevo:** los GIF de GIPHY que Twitch deja mandar en el chat (suscriptores de nivel 2 o más) ahora se ven como imagen en la fuente y en el chat destacado, en vez del texto «[… GIF by …]».

### English

- **New:** the GIPHY GIFs that Twitch lets viewers send in chat (tier 2 subscribers and above) now show as an image in the source and in the featured chat, instead of the "[… GIF by …]" text.

## 2.5.6

### Español

- **Error corregido:** con «Solo leer mensajes del chat destacado» y «Leer solo donaciones y suscripciones» activas a la vez, la voz no leía las donaciones. Ahora las dos se suman: lee los mensajes que destacas y también las donaciones y suscripciones.
- **Error corregido:** en Ajustes → Voz, las casillas «Leer Twitch», «Leer YouTube»… se veían recortadas.

### English

- **Bug fixed:** with "Only read featured chat messages" and "Read only donations and subscriptions" both on, the voice did not read donations. Now the two add up: it reads the messages you feature and also donations and subscriptions.
- **Bug fixed:** in Settings → Voice, the "Read Twitch", "Read YouTube"… checkboxes looked cut off.

## 2.5.5

### Español

- **Error corregido:** «Buscar actualizaciones» fallaba a veces con un error 403 de GitHub. Ahora, si GitHub rechaza la consulta, el plugin averigua la última versión por otra vía.

### English

- **Bug fixed:** "Check for updates" sometimes failed with a 403 error from GitHub. Now, if GitHub rejects the request, the plugin finds the latest version another way.

## 2.5.4

### Español

- **Nuevo:** botón «Enviar donación de prueba» en la rueda del dock y en la pestaña Voz. Muestra, y lee si la voz está activada, una donación, suscripción, regalo o raid de ejemplo, uno distinto cada vez.
- Los mensajes de prueba ahora incluyen también Super Chats con sus colores, Kicks, regalos de suscripciones y raids.

### English

- **New:** "Send a test donation" button in the dock's gear menu and in the Voice tab. It shows, and reads if the voice is on, a sample donation, subscription, gift or raid, a different one each time.
- Test messages now also include Super Chats with their colors, Kicks, gifted subs and raids.

## 2.5.3

### Español

- **Nuevo:** casilla «Leer solo donaciones y suscripciones» en la pestaña Voz. La voz ignora el chat normal y lee solo Super Chats, bits, Kicks, donaciones, suscripciones, membresías, regalos de suscripciones y raids.

### English

- **New:** "Read only donations and subscriptions" checkbox in the Voice tab. The voice ignores the normal chat and reads only Super Chats, bits, Kicks, donations, subscriptions, memberships, gifted subs and raids.

## 2.5.2

### Español

- **Nuevo:** casilla «Solo leer mensajes del chat destacado» en la pestaña Voz. Con ella la voz no lee todo el chat: solo el mensaje que destacas desde el dock.

### English

- **New:** "Only read featured chat messages" checkbox in the Voice tab. With it the voice does not read the whole chat: only the message you feature from the dock.

## 2.5.1

### Español

- **Nuevo:** la fuente de espectadores tiene la disposición «Solo el total»: muestra los iconos de las plataformas en directo y un único número con la suma de todos los espectadores.

### English

- **New:** the viewers source has the "Only the total" layout: it shows the icons of the live platforms and a single number with the sum of all viewers.

## 2.5.0

### Español

- **Nuevo:** emotes de 7TV, BetterTTV y FrankerFaceZ como imagen en Twitch (y los de 7TV en Kick).
- **Nuevo:** insignias reales de cada plataforma (suscripción con sus meses, moderador, VIP, eventos, nivel de Kick…), ahora en el grupo «Logos e insignias» de la fuente.
- **Nuevo:** se ve a quién responde cada mensaje (Twitch, Kick y Starvios) y se resalta el primer mensaje de cada persona en Twitch.
- **Nuevo:** encuestas, predicciones y mensaje fijado arriba del chat (YouTube, Kick y Starvios).
- **Nuevo en Kick:** canjes de recompensas, Kicks, suscripciones, regalos y hosts.
- Todo se puede apagar en las propiedades de la fuente o en Herramientas → Multichat.

### English

- **New:** 7TV, BetterTTV and FrankerFaceZ emotes as pictures on Twitch (and 7TV's on Kick).
- **New:** each platform's real badges (subscription with its months, moderator, VIP, events, Kick level…), now in the source's "Logos and badges" group.
- **New:** shows who each message replies to (Twitch, Kick and Starvios) and highlights each person's first message on Twitch.
- **New:** polls, predictions and the pinned message above the chat (YouTube, Kick and Starvios).
- **New on Kick:** reward redemptions, Kicks, subscriptions, gifts and hosts.
- Everything can be turned off in the source's properties or in Tools → Multichat.

## 2.4.4.3

### Español

- **Twitch, el token se renueva solo:** en Configuración → Canales hay campos para el refresh token y, si usas tu propia aplicación de Twitch, su Client ID y Client secret. Cuando el token caduca, se pide uno nuevo y se guarda sin cortar el chat.

### English

- **Twitch, the token renews itself:** Settings → Channels has fields for the refresh token and, with your own Twitch application, its Client ID and Client secret. When the token expires a new one is requested and saved without dropping the chat.

## 2.4.4.2

### Español

- **Voz por plataforma:** en Configuración → Voz, cada plataforma tiene su propio modo (como arriba, leer, solo sonido, o sonido y leer) y elige de quién: todos, solo eventos (regalos, seguidores, suscripciones, cofres, bits, canjes, raids), solo moderadores (con el dueño del canal) o moderadores y eventos.

### English

- **Voice per platform:** in Settings → Voice, each platform has its own mode (same as above, read, sound only, or sound and read) and chooses whose messages: everyone, events only (gifts, follows, subs, chests, bits, redemptions, raids), moderators only (with the channel owner) or moderators and events.

## 2.4.4.1

### Español

- **Fork de L4l3y3nd4:** el actualizador busca las versiones en este fork, así que actualizar ya no borra los cambios propios.
- **TikTok:** avisa y lee en voz alta los nuevos seguidores, las suscripciones y los cofres, además de todos los regalos.
- **Twitch:** bits, suscripciones, resuscripciones, suscripciones regaladas (una sola línea por tanda) y raids con su aviso traducido y leído en voz alta.
- **Twitch, con token (Ajustes → Canales):** seguidores y todos los canjes de puntos del canal, con el nombre de la recompensa.

### English

- **L4l3y3nd4 fork:** the updater looks for releases in this fork, so updating no longer wipes the custom changes.
- **TikTok:** announces and reads aloud new followers, subscriptions and treasure chests, besides every gift.
- **Twitch:** bits, subs, resubs, gifted subs (one line per batch) and raids with a translated line that is read aloud.
- **Twitch, with a token (Settings → Channels):** followers and every channel points redemption, with the reward name.
## 2.4.4

### Español

- **Error corregido:** el emote de GTA VI de Starvios (`:starvios_gtavi:`) salía como texto en el chat. Ahora se ve como imagen, igual que en la web de Starvios.

### English

- **Bug fixed:** Starvios' GTA VI emote (`:starvios_gtavi:`) showed up as text in the chat. It now shows as an image, like on the Starvios website.

## 2.4.3

### Español

- **Mejora:** la ventana flotante del chat se adapta a su tamaño. Al estirarla, el chat ocupa toda la ventana (más ancha, líneas más largas; más alta, más mensajes) en vez de solo agrandarse la imagen. En horizontal, la letra crece con el alto de la ventana.

### English

- **Improvement:** the chat's floating window adapts to its size. When you stretch it, the chat fills the whole window (wider, longer lines; taller, more messages) instead of just scaling the image. In horizontal mode, the text grows with the window's height.

## 2.4.2

### Español

- **Error corregido:** los mensajes de Starvios no aparecían. Starvios cambió la forma en que reparte su chat y el plugin ya escucha la nueva; siguen llegando al instante.

### English

- **Bug fixed:** Starvios messages were not showing up. Starvios changed how it delivers its chat and the plugin now listens to the new way; they still arrive instantly.

## 2.4.1

### Español

- **Error corregido:** en YouTube los mensajes tardaban en aparecer o el chat parecía dejar de leerlos.
- Un fallo momentáneo de YouTube ya no cierra el chat y, tras un corte, se recuperan los mensajes escritos mientras tanto.
- El chat de YouTube se consulta cada 2 segundos (antes cada 6) y se leen todos los mensajes, no solo los destacados.
- **Nuevo:** este aviso muestra qué trae cada versión.

### English

- **Bug fixed:** on YouTube, messages were slow to show up or the chat seemed to stop reading them.
- A momentary YouTube failure no longer closes the chat and, after an outage, messages written meanwhile are recovered.
- YouTube chat is checked every 2 seconds (it was every 6) and every message is read, not only the top ones.
- **New:** this notice shows what each version brings.
