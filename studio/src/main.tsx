import React, { lazy, Suspense } from "react";
import ReactDOM from "react-dom/client";
import { IS_WEB } from "./companion/env";
import { ThemeProvider } from "./theme";
import "./index.css";

// The hosted web Companion ships without the Studio (emulator, builds, local server)
const Root = IS_WEB ? lazy(() => import("./CompanionApp")) : lazy(() => import("./App"));

if (IS_WEB) document.title = "MatOS Companion";

ReactDOM.createRoot(document.getElementById("root")!).render(
  <React.StrictMode>
    <ThemeProvider>
      <Suspense fallback={null}>
        <Root />
      </Suspense>
    </ThemeProvider>
  </React.StrictMode>
);
