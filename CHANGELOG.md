# Changelog

Each `## <version>` section becomes the description of that release, and the plugin's updater shows
its items before installing (the Spanish ones when OBS is in Spanish, the English ones otherwise).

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
